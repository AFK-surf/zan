#!/usr/bin/env bash
# Unit tests for .github/scripts/classify-ci-changes.sh and .github/workflows/ci.yml gating.
set -euo pipefail

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(CDPATH= cd -- "${HERE}/../.." && pwd)"
SCRIPT="${HERE}/classify-ci-changes.sh"
CI_YML="${ROOT}/.github/workflows/ci.yml"
JUDGE="${HERE}/integration-required.py"

WORK_ROOT="${TMPDIR:-/tmp}"
if [[ "$(uname -s)" == "Linux" ]] && [[ -z "${TMPDIR:-}" || "${TMPDIR}" == "/tmp" || "${TMPDIR}" == "/tmp/" ]] \
  && [[ -d /dev/shm && -w /dev/shm ]]; then
  SHM_AVAIL_KB="$(df -Pk /dev/shm 2>/dev/null | awk 'NR==2 { print $4 }')"
  if [[ "${SHM_AVAIL_KB:-0}" =~ ^[0-9]+$ ]] && [[ "${SHM_AVAIL_KB}" -ge 524288 ]]; then
    WORK_ROOT="/dev/shm"
  fi
fi
WORK="$(mktemp -d "${WORK_ROOT}/test-classify-ci-changes.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

REPO="${WORK}/repo"
mkdir -p "${REPO}"
git -C "${REPO}" init -q
git -C "${REPO}" config user.name "Test"
git -C "${REPO}" config user.email "test@example.com"
# the parts below write objects side by side: no automatic gc under them
git -C "${REPO}" config gc.auto 0
printf 'init\n' > "${REPO}/README.md"
# leak_long is answered by the classified repository's own ui/scripts/verify-native-ui.sh, so the fixture carries it.
mkdir -p "${REPO}/ui/scripts"
cp "${ROOT}/ui/scripts/verify-native-ui.sh" "${REPO}/ui/scripts/verify-native-ui.sh"
git -C "${REPO}" add README.md ui/scripts/verify-native-ui.sh
git -C "${REPO}" commit -q -m "base"
BASE_SHA="$(git -C "${REPO}" rev-parse HEAD)"
# The fixture repository. Its working tree stays the base commit's (the classifier runs the verify-native-ui.sh it
# holds): commit_paths makes its commits from git objects alone, and a fixture built by hand is built in a working
# tree of its own (own_tree).
FIXTURE="${REPO}"
BASE_INDEX="${WORK}/base.index"
GIT_INDEX_FILE="${BASE_INDEX}" git -C "${REPO}" read-tree "${BASE_SHA}"
DUMMY_BLOB="$(printf 'change fixture\n' | git -C "${REPO}" hash-object -w --stdin)"
STUB_CXX="${WORK}/stub-cxx"
cat > "${STUB_CXX}" <<'EOF'
#!/bin/sh
if [ "$1" = --version ]; then echo clang; exit 0; fi
exit 0
EOF
chmod +x "${STUB_CXX}"

PASS_COUNT=0
PART=main # the part running (each keeps its classifier outputs in a file of its own)
fail() {
  echo "test-classify-ci-changes: FAIL: $*" >&2
  exit 1
}

commit_paths() { # <path>...: print a commit on ${PARENT:-BASE_SHA} that adds a line to each path (no checkout)
  local parent="${PARENT:-${BASE_SHA}}" index rel entry mode blob tree
  # Keep temporary indexes under WORK for bulk cleanup when all parts finish.
  local -a updates=()
  index="${WORK}/idx.${PART}.${BASHPID:-$$}"
  if [[ "${parent}" == "${BASE_SHA}" ]]; then
    cp "${BASE_INDEX}" "${index}"
  else
    rm -f "${index}"
    GIT_INDEX_FILE="${index}" git -C "${REPO}" read-tree "${parent}"
  fi
  for rel in "$@"; do
    # appended, so a file of the base commit changed here keeps what it had (verify-native-ui.sh still answers)
    if [[ "${parent}" == "${BASE_SHA}" && "${rel}" != "README.md" && "${rel}" != "ui/scripts/verify-native-ui.sh" ]]; then
      updates+=(--cacheinfo "100644,${DUMMY_BLOB},${rel}")
      continue
    fi
    entry="$(GIT_INDEX_FILE="${index}" git -C "${REPO}" ls-files -s -- ":(literal)${rel}")"
    mode=100644 blob=""
    if [[ -n "${entry}" ]]; then
      read -r mode blob _ <<< "${entry}"
    fi
    if [[ -n "${blob}" ]]; then
      blob="$({ git -C "${REPO}" cat-file blob "${blob}"; printf 'change %s\n' "${rel}"; } | git -C "${REPO}" hash-object -w --stdin)"
    else
      blob="${DUMMY_BLOB}"
    fi
    GIT_INDEX_FILE="${index}" git -C "${REPO}" update-index --add --cacheinfo "${mode},${blob},${rel}"
  done
  if (( ${#updates[@]} )); then
    GIT_INDEX_FILE="${index}" git -C "${REPO}" update-index --add "${updates[@]}"
  fi
  tree="$(GIT_INDEX_FILE="${index}" git -C "${REPO}" write-tree)"
  git -C "${REPO}" commit-tree "${tree}" -p "${parent}" -m "change fixture"
}

own_tree() { # <name>: a working tree of its own at the base commit for a fixture built by hand; REPO names it
  REPO="${WORK}/tree-$1"
  git -C "${FIXTURE}" worktree add -q --detach "${REPO}" "${BASE_SHA}"
}

# For a merge_group event the third column (pr_base) is merge_group.base_sha. assert_case compares the outputs but
# patch_cold, which assert_cold checks on its own (section 16).
run_classifier() { # <event> <pr_base> <push_before> <head_sha> <out_file>
  local event="$1" pr_base="$2" push_before="$3" head_sha="$4" out_file="$5" mg_base=""
  if [[ "${event}" == "merge_group" ]]; then
    mg_base="${pr_base}"
    pr_base=""
  fi
  : > "${out_file}"
  EVENT_NAME="${event}" \
  PR_BASE_SHA="${pr_base}" \
  PUSH_BEFORE_SHA="${push_before}" \
  MERGE_GROUP_BASE_SHA="${mg_base}" \
  HEAD_SHA="${head_sha}" \
  REPO_DIR="${REPO}" \
  GITHUB_OUTPUT="${out_file}" \
    bash "${SCRIPT}" 2>/dev/null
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
  local want_ui_win_pr="${11:-false}"
  local want_updater_mac="${12:-auto}"
  local want_ui_mac_pr="${13:-false}"
  local want_updater_win_sfx_pr="${14:-false}"
  if [[ "${want_updater_mac}" == "auto" ]]; then
    if [[ "${event}" == "push" || "${event}" == "workflow_dispatch" ]]; then
      want_updater_mac=true
    else
      want_updater_mac=false
    fi
  fi
  # the updater column says true (both updater jobs), false (neither) or just one OS
  local want_updater_win="${want_updater}"
  if [[ "${want_updater}" == "linux" ]]; then
    want_updater=true
    want_updater_win=false
  elif [[ "${want_updater}" == windows ]]; then
    want_updater=false
    want_updater_win=true
  fi

  local out_file="${WORK}/out.${PART}.txt"
  run_classifier "${event}" "${pr_base}" "${push_before}" "${head_sha}" "${out_file}"

  local got="" want line cold=0
  while IFS= read -r line || [[ -n "$line" ]]; do
    case "$line" in
      patch_cold=true|patch_cold=false) cold=$((cold + 1)) ;;
      *) got+="$line"$'\n' ;;
    esac
  done < "$out_file"
  if [[ "$cold" != 1 ]]; then
    fail "${name}: patch_cold missing, duplicated or malformed:
$(<"$out_file")"
  fi
  local want_sfx=$want_updater_win
  if [[ "$event" == schedule ]]; then want_sfx=false; fi
  printf -v want 'updater=%s\nupdater_win=%s\nupdater_win_sfx=%s\nupdater_win_sfx_pr=%s\nupdater_mac=%s\ninstaller=%s\nui_mac=%s\nui_mac_pr=%s\nui_offline=%s\nui_win=%s\nui_win_pr=%s\nbrowser=%s\nleak_long=%s\n' \
    "${want_updater}" "${want_updater_win}" "$want_sfx" "${want_updater_win_sfx_pr}" "${want_updater_mac}" "${want_installer}" "${want_ui}" "${want_ui_mac_pr}" "${want_ui}" "${want_ui}" "${want_ui_win_pr}" "${want_browser}" "${want_leak_long}"
  if [[ "${got}" != "${want}" ]]; then
    fail "${name}: got:
${got}
want:
${want}"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

part_paths() { # sections 1-5b: what each path switches on
# 1. Docs / site / unrelated metadata -> all false
HEAD="$(commit_paths docs/architecture.md site/index.html scripts/site/build.mjs CHANGELOG.md LICENSE .gitignore .github/workflows/pages.yml)"
assert_case "pr-docs-and-site-only" pull_request "${BASE_SHA}" "" "${HEAD}" false false false false
assert_case "push-main-docs-and-site-only" push "" "${BASE_SHA}" "${HEAD}" false false false false

# 1b. pr-redlines.yml -> Linux updater (packaging.test.mjs tests it)
HEAD="$(commit_paths .github/workflows/pr-redlines.yml)"
assert_case "pr-redlines-yml" pull_request "${BASE_SHA}" "" "${HEAD}" linux false false false
assert_case "push-main-pr-redlines-yml" push "" "${BASE_SHA}" "${HEAD}" linux false false false

# 2. updater / installer -> updater + installer only (must NOT occupy macos-15 ui)
HEAD="$(commit_paths updater/pion/src/manifest.pion)"
assert_case "pr-updater-no-ui" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false true
assert_case "push-main-updater-no-ui" push "" "${BASE_SHA}" "${HEAD}" true true false false false false true

# 2a. ...except the updater's macOS branches: native-ui runs updater/pion's tests on macos-15, where its macOS-only
#     tests run (quarantine through xattr), so those files turn ui on, and no browser. Every updater/pion/src file that
#     branches on macOS is held to that.
HEAD="$(commit_paths updater/pion/src/platform_mac.pion)"
assert_case "pr-updater-mac-platform" pull_request "${BASE_SHA}" "" "${HEAD}" true true true false false false true
assert_case "merge-group-updater-mac-platform" merge_group "${BASE_SHA}" "" "${HEAD}" true true true false false false true
assert_case "push-main-updater-mac-platform" push "" "${BASE_SHA}" "${HEAD}" true true true false false false true
HEAD="$(commit_paths updater/pion/src/platform_mac_test.pion)"
assert_case "merge-group-updater-mac-platform-test" merge_group "${BASE_SHA}" "" "${HEAD}" true true true false false false true
while IFS= read -r MAC_PATH; do
  HEAD="$(commit_paths "${MAC_PATH}")"
  assert_case "merge-group-updater-macos-branch ${MAC_PATH}" merge_group "${BASE_SHA}" "" "${HEAD}" true true true false false false true
done < <(git -C "${ROOT}" grep -l -F '"macos"' -- 'updater/pion/src/*.pion')

HEAD="$(commit_paths updater/pion/src/machine_client.pion)"
assert_case "push-main-updater-client-no-ui" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths updater/pion/res/updater.rc)"
assert_case "push-main-updater-res" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths installer/ui/src/main.pion)"
assert_case "pr-installer-no-ui" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false

# 2b. scripts/release/native-host-check.mjs -> Linux updater + ui + browser; other scripts/release/* -> updater + installer
HEAD="$(commit_paths scripts/release/native-host-check.mjs)"
assert_case "pr-release-native-host-check" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
assert_case "push-main-release-native-host-check" push "" "${BASE_SHA}" "${HEAD}" linux false true true

HEAD="$(commit_paths scripts/release/win-pion-build.mjs)"
assert_case "push-main-win-pion-build" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths scripts/release/adr010_real_upgrade_drill.py)"
assert_case "pr-release-drill-py" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false

HEAD="$(commit_paths scripts/release/zan.ico)"
assert_case "push-main-zan-ico" push "" "${BASE_SHA}" "${HEAD}" true true false false

# 3. Both dep pins -> installer + ui + browser. ui/deps.env also pins both updater parity toolchains.
HEAD="$(commit_paths ui/deps.env)"
assert_case "pr-ui-deps-env" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true true true true true true
assert_case "push-main-ui-deps-env" push "" "${BASE_SHA}" "${HEAD}" true true true true true true true true true
assert_case "merge-group-ui-deps-env" merge_group "${BASE_SHA}" "" "${HEAD}" true true true true true true true true true

HEAD="$(commit_paths installer/deps.env)"
assert_case "pr-installer-deps-env" pull_request "${BASE_SHA}" "" "${HEAD}" false true true true false true auto true false
assert_case "push-main-installer-deps-env" push "" "${BASE_SHA}" "${HEAD}" false true true true false true auto true false

# 3b. the icon pack scripts -> installer + ui + browser, and the Linux updater (packaging.test.mjs runs them)
HEAD="$(commit_paths ui/scripts/icon_map.txt ui/scripts/icon_pack_empty/pack.pion.in)"
assert_case "pr-icon-pack" pull_request "${BASE_SHA}" "" "${HEAD}" linux true true true

# 4. ui/* -> ui + browser (all packages & scripts, including non-ASCII UTF-8 and newline paths);
#    verify-native-ui.sh -> the Linux updater too (it answers leak_long, which the checks of section 11 it runs hold)
HEAD="$(commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-ui-zan-shell" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true

HEAD="$(commit_paths ui/packages/frame_log/desktop_mac.mm)"
assert_case "pr-ui-frame-log" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true

HEAD="$(commit_paths ui/packages/proto/ui_contracts.pion)"
assert_case "pr-ui-proto" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true

HEAD="$(commit_paths ui/scripts/verify-native-ui.sh)"
assert_case "pr-ui-verify-script" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true true

HEAD="$(commit_paths ui/scripts/check-pr-budget.sh)"
assert_case "pr-ui-check-pr-budget" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true false

HEAD="$(commit_paths "ui/packages/zan_shell/src/侧栏.pion")"
assert_case "pr-ui-non-ascii-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
assert_case "push-main-ui-non-ascii-path" push "" "${BASE_SHA}" "${HEAD}" false false true true

NL_PATH=$'ui/packages/zan_shell/src/line1\nline2.pion'
HEAD="$(commit_paths "${NL_PATH}")"
assert_case "pr-ui-newline-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
assert_case "push-main-ui-newline-path" push "" "${BASE_SHA}" "${HEAD}" false false true true

# 5. engine/* & engine-manifest.json -> Linux updater + ui, never the Windows updater job; browser for what the real
#    browser cases read (the ABI headers zan_*_abi.h, engine/VERSION, engine/scripts/* but the patch applier,
#    engine-manifest.json) and for any other engine path not known to be engine source
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h)"
assert_case "pr-engine-invar-abi" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true true
assert_case "push-main-engine-invar-abi" push "" "${BASE_SHA}" "${HEAD}" linux false true true true
for ABI in engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h engine/overlay/chrome/browser/ui/zan/zan_next_abi.h; do
  HEAD="$(commit_paths "${ABI}")"
  assert_case "pr-engine-abi-${ABI}" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
  assert_case "push-main-engine-abi-${ABI}" push "" "${BASE_SHA}" "${HEAD}" linux false true true
done

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_session_placement.cc)"
assert_case "pr-engine-session-placement" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_crash_recovery.cc)"
assert_case "push-main-engine-crash-recovery" push "" "${BASE_SHA}" "${HEAD}" linux false true false

HEAD="$(commit_paths engine/scripts/sync-engine.mjs)"
assert_case "pr-engine-sync-engine" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
assert_case "push-main-engine-sync-engine" push "" "${BASE_SHA}" "${HEAD}" linux false true true

HEAD="$(commit_paths engine-manifest.json)"
assert_case "pr-engine-manifest" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true

HEAD="$(commit_paths engine/VERSION)"
assert_case "pr-engine-version" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
assert_case "push-main-engine-version" push "" "${BASE_SHA}" "${HEAD}" linux false true true

# 5b. Engine source (engine/overlay/* but the ABI headers, and the patch applier with its test) -> no browser:
#     headers, build files and assets as much as .cc, in any mix with offline tests, and names that only look like
#     an ABI header's
for SOURCE in engine/overlay/chrome/browser/ui/zan/zan_inset_corner_masks.h engine/overlay/chrome/browser/ui/zan/BUILD.gn \
  engine/overlay/chrome/browser/ui/zan/zan_abi_notes.h engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h.in \
  engine/overlay/chrome/browser/ui/tabs/zan_diag_abi.h engine/overlay/chrome/browser/ui/zan/diag_abi.h \
  engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm engine/overlay/chrome/browser/ui/tabs/tab_strip_model.cc \
  engine/overlay/chrome/app/theme/zan/product_logo.svg engine/patches/0001-startup-and-crash.patch engine/patches/manifest.json \
  engine/scripts/patch-manifest.mjs engine/scripts/patch-manifest.test.mjs "engine/overlay/chrome/browser/ui/zan/嵌入.h" $'engine/overlay/chrome/browser/ui/zan/line1\nline2.h'; do
  HEAD="$(commit_paths "${SOURCE}")"
  assert_case "pr-engine-source-${SOURCE}" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false
  assert_case "push-main-engine-source-${SOURCE}" push "" "${BASE_SHA}" "${HEAD}" linux false true false
done
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/BUILD.gn engine/overlay/chrome/browser/ui/zan/zan_inset_corner_masks.cc \
  engine/overlay/chrome/browser/ui/zan/zan_inset_corner_masks.h engine/overlay/chrome/browser/ui/zan/zan_inset_corner_policy.h \
  engine/patches/0004-sidebar-and-frame.patch engine/scripts/patch-manifest.mjs ui/scripts/compact_header_policy_test.py \
  ui/scripts/inset_corner_masks_test.py)"
assert_case "pr-engine-source-with-offline-tests" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false false true

#     what is left of engine/ keeps the browser: the other scripts (the cases run sync-engine and e2e-real-engine, and a
#     script nobody has looked at yet is not known to be out of them), build arguments, and names that only begin like
#     the patch applier's or its directories
for KEPT in engine/scripts/e2e-real-engine.mjs engine/scripts/e2e-cdp-client.mjs engine/scripts/e2e-ax-helper.mjs \
  engine/scripts/new-tool.mjs engine/scripts/patch-manifest.mjs.bak engine/scripts/patch-manifest-win.mjs \
  engine/scripts/lib/patch-manifest.mjs engine/gn/win.gn engine/patches.txt engine/overlay.txt; do
  HEAD="$(commit_paths "${KEPT}")"
  assert_case "pr-engine-keeps-browser-${KEPT}" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
done
#     one path that keeps the browser among engine source keeps it; so does an ABI header renamed to an ordinary one
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc engine/scripts/e2e-real-engine.mjs)"
assert_case "pr-engine-source-and-e2e-script" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-engine-source-and-ui-package" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc updater/pion/src/update_command.pion)"
assert_case "pr-engine-source-and-updater" pull_request "${BASE_SHA}" "" "${HEAD}" true true true false false false true
own_tree abi-rename
mkdir -p "${REPO}/engine/overlay/chrome/browser/ui/zan"
printf 'typedef struct ZanInvarAbi ZanInvarAbi;\nvoid zan_attach(void);\nvoid zan_detach(void);\nvoid zan_frame(void);\n' \
  > "${REPO}/engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h"
git -C "${REPO}" add engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h
git -C "${REPO}" commit -q -m "add the ABI header before rename"
PRE_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" mv engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h engine/overlay/chrome/browser/ui/zan/zan_embed_surface.h
git -C "${REPO}" commit -q -m "rename the ABI header"
POST_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
assert_case "pr-engine-abi-renamed" pull_request "${PRE_RENAME_SHA}" "" "${POST_RENAME_SHA}" linux false true true true
assert_case "push-main-engine-abi-renamed" push "" "${PRE_RENAME_SHA}" "${POST_RENAME_SHA}" linux false true true true
REPO="${FIXTURE}"
}

part_paths_more() { # sections 5c-11: offline tests, fail-closed paths, renames, the bulk diff, fallbacks, leak_long
# 5c. An offline test beside its runners (ui/scripts/*_test.{py,cc,cc.in}) -> ui without browser; anything below
#     ui/scripts/ (real_browser/ is what the cases run), and every other script, keeps it
for OFFLINE in ui/scripts/store_io_test.py ui/scripts/mru_switcher_host_test.py \
  ui/scripts/address_anchor_policy_test.cc ui/scripts/window_padding_test.cc.in \
  ui/scripts/real_browser_userdata_test.py "ui/scripts/侧栏_test.py" $'ui/scripts/line1\nline2_test.cc'; do
  HEAD="$(commit_paths "${OFFLINE}")"
  assert_case "pr-offline-test-${OFFLINE}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true false
  assert_case "push-main-offline-test-${OFFLINE}" push "" "${BASE_SHA}" "${HEAD}" false false true false
done
HEAD="$(commit_paths ui/scripts/win_layout_policy_test.cc)"
assert_case "pr-offline-test-win-layout" pull_request "${BASE_SHA}" "" "${HEAD}" false false true false false true
assert_case "push-main-offline-test-win-layout" push "" "${BASE_SHA}" "${HEAD}" false false true false false true
for KEPT in ui/scripts/real_browser/profiles.py ui/scripts/real_browser/userdata_test.py ui/scripts/real_browser/deep/probe_test.cc \
  ui/scripts/helpers/shared_test.py ui/scripts/appkit_smoke.m \
  ui/scripts/fetch-deps.sh ui/scripts/store_io_test.py.bak ui/scripts/store_io_test.pyc \
  ui/scripts/store_io_tests.py ui/scripts/window_padding_test.cc.inc ui/packages/zan_shell/src/store_test.py \
  ui/scriptsx_test.py; do
  HEAD="$(commit_paths "${KEPT}")"
  assert_case "pr-ui-keeps-browser-${KEPT}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
done
for KEPT_WIN in ui/scripts/run_win_tests.py ui/scripts/win_embed_smoke.c; do
  HEAD="$(commit_paths "${KEPT_WIN}")"
  assert_case "pr-ui-keeps-browser-${KEPT_WIN}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false true
done
HEAD="$(commit_paths ui/scripts/store_io_test.py ui/scripts/real_browser/profiles.py)"
assert_case "pr-offline-test-and-real-browser" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
HEAD="$(commit_paths ui/scripts/store_io_test.py ui/deps.env)"
assert_case "pr-offline-test-and-deps-env" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true true true true true true
#     an offline test moved under real_browser/ is a change to real_browser/ (and one moved out of it too)
own_tree offline-move
mkdir -p "${REPO}/ui/scripts/real_browser"
printf 'import unittest\n\n\nclass ProbeTest(unittest.TestCase):\n    def test_probe(self):\n        self.assertTrue(True)\n' \
  > "${REPO}/ui/scripts/probe_test.py"
git -C "${REPO}" add ui/scripts/probe_test.py
git -C "${REPO}" commit -q -m "add an offline test before rename"
PRE_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" mv ui/scripts/probe_test.py ui/scripts/real_browser/probe_test.py
git -C "${REPO}" commit -q -m "move the test under real_browser"
POST_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
assert_case "pr-offline-test-moved-into-real-browser" pull_request "${PRE_RENAME_SHA}" "" "${POST_RENAME_SHA}" false false true true
assert_case "pr-offline-test-moved-out-of-real-browser" pull_request "${POST_RENAME_SHA}" "" "${PRE_RENAME_SHA}" false false true true
REPO="${FIXTURE}"

# 6. Classifier script & its test -> the Linux updater only (packaging.test.mjs holds pr-redlines.yml to run this file)
HEAD="$(commit_paths .github/scripts/classify-ci-changes.sh .github/scripts/test-classify-ci-changes.sh)"
assert_case "pr-classifier-self" pull_request "${BASE_SHA}" "" "${HEAD}" linux false false false

# 7. Fail-closed negative controls: unknown root file, new action, ci.yml, release.yml -> all jobs true
#    (leak_long is no job: the diff is known here, and only ci.yml of these is one of the long leak gate's paths)
HEAD="$(commit_paths unknown-root-config.toml)"
assert_case "fail-closed-unknown-root-file" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true false true true true true

HEAD="$(commit_paths .github/actions/new-browser-action/action.yml)"
assert_case "fail-closed-new-action" push "" "${BASE_SHA}" "${HEAD}" true true true true false true true true true

HEAD="$(commit_paths .github/workflows/release.yml)"
assert_case "fail-closed-release-yml" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true false true true true true

# 8. Moving/renaming a native file to docs/ must still classify the deleted source path (--no-renames)
own_tree native-to-docs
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
REPO="${FIXTURE}"

# 9. Large batch (>80 KB path list): single ci.yml vs ci.yml + 1,600 docs must match identically (zero SIGPIPE)
HEAD_SINGLE="$(commit_paths .github/workflows/ci.yml)"
assert_case "pr-ci-yml-single" pull_request "${BASE_SHA}" "" "${HEAD_SINGLE}" true true true true true true true true true
assert_case "push-ci-yml-single" push "" "${BASE_SHA}" "${HEAD_SINGLE}" true true true true true true true true true

own_tree bulk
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
echo "${BULK_BYTES}" > "${WORK}/bulk_bytes"
assert_case "pr-ci-yml-plus-1600-docs" pull_request "${BASE_SHA}" "" "${HEAD_BULK}" true true true true true true true true true
assert_case "push-ci-yml-plus-1600-docs" push "" "${BASE_SHA}" "${HEAD_BULK}" true true true true true true true true true
REPO="${FIXTURE}"

# 10. push: main WITHOUT reachable before SHA falls back to all true (leak_long too: what changed cannot be told)
HEAD="$(commit_paths docs/only.md)"
assert_case "push-main-empty-before" push "" "" "${HEAD}" true true true true true true auto true true
assert_case "push-main-zero-before" push "" "0000000000000000000000000000000000000000" "${HEAD}" true true true true true true auto true true
assert_case "push-main-unreachable-before" push "" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${HEAD}" true true true true true true auto true true
assert_case "schedule-cache-jobs" schedule "" "" "${HEAD}" windows true true false false false
SCHEDULE_CRON="17 */4 * * *" assert_case "schedule-cache-cron" schedule "" "" "${HEAD}" windows true true false false false
out_patrol="${WORK}/out.${PART}.patrol.txt"
SCHEDULE_CRON="47 */4 * * *" run_classifier schedule "" "" "${HEAD}" "${out_patrol}"
want_patrol=$'updater=false\nupdater_win=false\nupdater_win_sfx=false\nupdater_win_sfx_pr=false\nupdater_mac=false\ninstaller=false\nui_mac=true\nui_mac_pr=false\nui_offline=false\nui_win=true\nui_win_pr=false\nbrowser=true\nleak_long=true\npatch_cold=false'
if [[ "$(cat "${out_patrol}")" != "${want_patrol}" ]]; then
  fail "schedule-full-patrol: got:
$(cat "${out_patrol}")
want:
${want_patrol}"
fi
PASS_COUNT=$((PASS_COUNT + 1))
assert_case "manual-full" workflow_dispatch "" "" "${HEAD}" true true true true true true auto true true

# 11. leak_long: true for each of verify-native-ui.sh's LEAK_LONG_PATHS (ui/deps.env, frame_log, the script itself,
#     zan_invar_abi.h and ci.yml are in the cases above), false for their neighbours
for LISTED in ui/packages/zan_shell/pion.toml ui/packages/zan_shell/pion.lock ui/packages/shell_ui/pion.toml \
  ui/packages/shell_ui/pion.lock ui/packages/zan_shell/src/entry.pion ui/packages/zan_shell/src/diagnostics.pion \
  ui/packages/zan_shell/src/zan_invar_bridge.c ui/packages/frame_log/pion.toml ui/scripts/appkit_leak_gate.m \
  ui/scripts/appkit_leak_judge.h; do
  HEAD="$(commit_paths "${LISTED}")"
  want_dep_pr=false
  case "${LISTED}" in ui/packages/*/pion.toml|ui/packages/*/pion.lock) want_dep_pr=true ;; esac
  assert_case "pr-leak-long-${LISTED}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true "${want_dep_pr}" auto "${want_dep_pr}"
  assert_case "push-main-leak-long-${LISTED}" push "" "${BASE_SHA}" "${HEAD}" false false true true true "${want_dep_pr}" auto "${want_dep_pr}"
done
for NEIGHBOUR in ui/packages/proto/pion.toml ui/packages/zan_shell/src/entry_test.pion ui/packages/zan_shell/src/view.pion \
  ui/packages/frame_log.md.pion ui/scripts/appkit_smoke.m ui/deps.env.bak; do
  HEAD="$(commit_paths "${NEIGHBOUR}")"
  want_dep_pr=false
  case "${NEIGHBOUR}" in ui/packages/*/pion.toml|ui/packages/*/pion.lock) want_dep_pr=true ;; esac
  assert_case "pr-leak-short-${NEIGHBOUR}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false "${want_dep_pr}" auto "${want_dep_pr}"
done
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_abi.hh)"
assert_case "pr-leak-short-engine-neighbour" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false false

# one listed path among others, and names git would quote without -z (not ASCII, a newline) under frame_log/
HEAD="$(commit_paths docs/notes.md updater/pion/pion.toml ui/packages/zan_shell/src/entry.pion)"
assert_case "pr-leak-long-among-others" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true true false true false true
HEAD="$(commit_paths "ui/packages/frame_log/帧记录.hpp")"
assert_case "pr-leak-long-non-ascii-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true
HEAD="$(commit_paths $'ui/packages/frame_log/line1\nline2.hpp')"
assert_case "pr-leak-long-newline-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true
# a newline cannot make a listed path out of two that are not
HEAD="$(commit_paths $'ui/packages/proto/a\nui/deps.env')"
assert_case "pr-leak-short-newline-not-listed" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false

# Exercise the independent Git path, and the classifier's sealed stream.
gate="${REPO}/ui/scripts/verify-native-ui.sh"
bash "$gate" --leak-long-not-due "$BASE_SHA" "$HEAD" || fail "short standalone diff"
if bash "$gate" --leak-long-not-due "$BASE_SHA" "$HEAD_SINGLE"; then fail "long standalone diff"; fi
stream="$WORK/leak.bin"
printf 'docs/a.md\0\0' > "$stream"
sum="$(cksum < "$stream")"
[[ "$(bash "$gate" --leak-long-from-diff "$stream" "$sum")" == not-due ]] || fail "valid stream"
reject_stream() {
  if bash "$gate" --leak-long-from-diff "$stream" "$1"; then fail "accepted $2 stream"; fi
}
printf 'docs/b.md\0\0' > "$stream"
reject_stream "$sum" changed
for bytes in '' '\0' 'docs/a.md' 'docs/a.md\0' 'docs/a.md\0\0ui/deps.env\0' 'ui/deps.env\0\0'; do
  printf '%b' "$bytes" > "$stream"
  reject_stream "$(cksum < "$stream")" "$bytes"
done
rm "$stream"
reject_stream "$sum" missing

# a listed file moved out of the list and changed still counts under the name it had (--no-renames)
own_tree entry-rename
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
REPO="${FIXTURE}"

# verify-native-ui.sh missing from the repository, or failing: the long form stays due
for BROKEN in missing failing; do
  own_tree "broken-${BROKEN}"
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
  REPO="${FIXTURE}"
done

# 11b. ui_win_pr: narrow PR trigger for native-ui-win on Windows-specific UI/reach-cache/overlay/patch paths only
for WIN_UI in ui/scripts/run_win_ci.py ui/scripts/run_win_tests.py ui/scripts/pion_reach_cache.py \
  ui/scripts/win_embed_smoke.c ui/scripts/check_win_sdk_headers.py ui/scripts/real_browser/windows.py \
  ui/native/zan_gpu_win.cpp ui/native/zan_gpu_win_api.h ui/native/zan_remote_win.cpp \
  ui/native/zan_remote_win_api.h ui/scripts/build-win-gpu.py ui/scripts/build-win-remote.py; do
  HEAD="$(commit_paths "${WIN_UI}")"
  assert_case "pr-ui-win-narrow-${WIN_UI}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false true
done
for WIN_OFFLINE_TEST in ui/scripts/compact_header_policy_test.py ui/scripts/context_menu_hooks_test.py \
  ui/scripts/context_menu_hooks_test.cc.in ui/scripts/little_zan_backdrop_test.py; do
  HEAD="$(commit_paths "${WIN_OFFLINE_TEST}")"
  assert_case "pr-ui-win-narrow-${WIN_OFFLINE_TEST}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true false false true
done
HEAD="$(commit_paths ui/packages/frame_log/desktop_win.cpp)"
assert_case "pr-ui-win-narrow-frame-log-win" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true true
for WIN_OVERLAY in engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc \
  engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_win.cc \
  engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy.h \
  engine/patches/0005-windows-compact-header.patch; do
  HEAD="$(commit_paths "${WIN_OVERLAY}")"
  assert_case "pr-ui-win-narrow-${WIN_OVERLAY}" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false false true
done
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_win_flyout_region.h)"
assert_case "pr-ui-win-narrow-flyout-region" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true false true
# Ignored *.md files matching win_* must NOT set ui_win_pr (alone or mixed with generic UI)
HEAD="$(commit_paths ui/scripts/win_notes.md)"
assert_case "pr-ui-win-off-ignored-md" pull_request "${BASE_SHA}" "" "${HEAD}" false false false false false false
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/win_notes.md)"
assert_case "pr-ui-win-off-overlay-md" pull_request "${BASE_SHA}" "" "${HEAD}" false false false false false false
HEAD="$(commit_paths ui/scripts/win_notes.md ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-ui-win-off-ignored-md-plus-sidebar" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false false
# Non-Windows PRs (macOS, docs, generic Pion UI, non-Win window tests) must keep ui_win_pr=false
for NON_WIN in ui/packages/zan_shell/src/sidebar.pion ui/scripts/appkit_smoke.m \
  ui/native/zan_gpu.c ui/native/zan_remote.m; do
  HEAD="$(commit_paths "${NON_WIN}")"
  assert_case "pr-ui-win-off-${NON_WIN}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false false
done
HEAD="$(commit_paths ui/scripts/build-mac-gpu.sh)"
assert_case "pr-ui-build-mac-gpu" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true true false false false true false
assert_case "push-main-ui-build-mac-gpu" push "" "${BASE_SHA}" "${HEAD}" linux false true true false false auto true false
HEAD="$(commit_paths ui/scripts/window_close_policy_test.cc)"
assert_case "pr-ui-win-off-window-close-policy" pull_request "${BASE_SHA}" "" "${HEAD}" false false true false false false
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm)"
assert_case "pr-ui-win-off-mac-overlay" pull_request "${BASE_SHA}" "" "${HEAD}" linux false true false false false

# 11c. updater_mac: conservative updater/pion/** + ui/deps.env + fail-closed + push/dispatch/empty diff;
#      non-updater paths (engine/*, ui/*, scripts/release/*, deps-icons.sh, build-mac-gpu.sh, check-pr-budget.sh) stay false.
for UPD_MAC_ON in updater/pion/pion.toml updater/pion/pion.lock updater/pion/updater/pion.lock \
  updater/pion/src/manifest.pion updater/pion/src/machine_client.pion; do
  HEAD="$(commit_paths "${UPD_MAC_ON}")"
  want_sfx_pr=false
  case "${UPD_MAC_ON}" in updater/pion/*pion.toml|updater/pion/*pion.lock) want_sfx_pr=true ;; esac
  assert_case "pr-updater-mac-on-${UPD_MAC_ON}" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false true false "${want_sfx_pr}"
done
HEAD="$(commit_paths updater/pion/src/manifest.pion ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-updater-mac-mixed-ui" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true false false true
assert_case "mq-updater-mac-mixed-ui" merge_group "${BASE_SHA}" "" "${HEAD}" true true true true false false true
HEAD="$(commit_paths ui/scripts/deps-icons.sh)"
assert_case "pr-updater-mac-off-deps-icons" pull_request "${BASE_SHA}" "" "${HEAD}" linux true true true false false false
HEAD="$(commit_paths scripts/release/adr010_real_upgrade_drill.py)"
assert_case "pr-updater-mac-off-release-script" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false false
HEAD="$(commit_paths installer/deps.env)"
assert_case "pr-updater-mac-off-installer-deps" pull_request "${BASE_SHA}" "" "${HEAD}" false true true true false true false true false
EMPTY_TREE="$(git -C "${REPO}" rev-parse "${BASE_SHA}^{tree}")"
EMPTY_HEAD="$(git -C "${REPO}" commit-tree "${EMPTY_TREE}" -p "${BASE_SHA}" -m "empty commit")"
assert_case "pr-updater-mac-empty-diff" pull_request "${BASE_SHA}" "" "${EMPTY_HEAD}" false false false false false false true

# 11d. ui_mac_pr & updater_win_sfx_pr: narrow PR front-shifting for dep pins, manifests/locks, and macOS/SFX harnesses
HEAD="$(commit_paths ui/scripts/popup_pointer_test.inc)"
assert_case "pr-ui-mac-popup-pointer-inc" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false false false true false
HEAD="$(commit_paths ui/scripts/popup_pointer_test.py)"
assert_case "pr-ui-mac-popup-pointer-py" pull_request "${BASE_SHA}" "" "${HEAD}" false false true false false false false true false
HEAD="$(commit_paths ui/scripts/build-mac-remote.sh)"
assert_case "pr-ui-mac-build-mac-remote" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false false false true false
HEAD="$(commit_paths scripts/release/test-win-machine-installer.ps1)"
assert_case "pr-sfx-test-win-machine-installer" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false false false true
HEAD="$(commit_paths scripts/release/package-win-sfx.mjs)"
assert_case "pr-sfx-package-win-sfx" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false false false true
HEAD="$(commit_paths updater/pion/sub/deep/pion.toml)"
assert_case "pr-sfx-updater-deep-pion-toml" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false true false true
HEAD="$(commit_paths updater/pion/foo_pion.toml)"
assert_case "pr-sfx-updater-foo-pion-toml-off" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false false true false false
HEAD="$(commit_paths ui/packages/shell_ui/view.pion)"
assert_case "pr-ordinary-ui-keeps-mac-and-sfx-pr-false" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false false false false false
}

part_held() { # sections 12-14: ci.yml's gates and the classifier held to what is read
# 12. Draft and ready PRs have identical gates. Also verify that leak_long reaches the leak gate.
python3 - "${CI_YML}" <<'PY'
import os, re, sys
from pathlib import Path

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
required_types = {"opened", "synchronize", "reopened"}
if "ready_for_review" in types:
    sys.exit("ci.yml must not rerun the same Linux checks when a draft becomes ready")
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

def eval_gh_if(expr_str, ui, event_name, draft, ui_win_pr=False, ui_mac_pr=False, updater_win_sfx=False, updater_win_sfx_pr=False, only_job=""):
    py = expr_str
    py = re.sub(r"needs\.changes\.outputs\.ui(?:_(?:mac|offline|win))? == 'true'", str(ui), py)
    py = py.replace("needs.changes.outputs.ui_win_pr == 'true'", str(ui_win_pr))
    py = py.replace("needs.changes.outputs.ui_mac_pr == 'true'", str(ui_mac_pr))
    py = py.replace("needs.changes.outputs.updater_win_sfx == 'true'", str(updater_win_sfx))
    py = py.replace("needs.changes.outputs.updater_win_sfx_pr == 'true'", str(updater_win_sfx_pr))
    py = py.replace("github.event_name != 'pull_request'", str(event_name != "pull_request"))
    py = py.replace("github.event_name != 'schedule'", str(event_name != "schedule"))
    py = py.replace("github.event_name != 'workflow_dispatch'", str(event_name != "workflow_dispatch"))
    py = py.replace("needs.changes.outputs.only_job == ''", str(only_job == ""))
    py = re.sub(r"needs\.changes\.outputs\.only_job == '([^']+)'", lambda m: str(only_job == m.group(1)), py)
    py = py.replace("&&", " and ").replace("||", " or ")
    if any(tok in py for tok in ("needs.", "github.")):
        sys.exit(f"unexpected unparsed token in if: {expr_str!r}")
    return bool(eval(py, {"__builtins__": {}}, {}))

cases = [
    ("draft PR with ui=true skips macOS", True, "pull_request", True, False, False),
    ("ready PR with ui=true skips macOS", True, "pull_request", False, False, False),
    ("ready PR with ui=true and ui_mac_pr=true runs macOS", True, "pull_request", False, True, True),
    ("ready PR with ui=false and ui_mac_pr=true skips macOS", False, "pull_request", False, True, False),
    ("ready PR with ui=false skips macOS", False, "pull_request", False, False, False),
    ("push main with ui=true runs macOS", True, "push", None, False, True),
    ("push main with ui=false skips macOS", False, "push", None, False, False),
    ("merge group with ui=true runs macOS", True, "merge_group", None, False, True),
    ("merge group with ui=false skips macOS", False, "merge_group", None, False, False),
]
for label, ui, ev, draft, mac_pr, want in cases:
    got = eval_gh_if(expr, ui, ev, draft, ui_mac_pr=mac_pr)
    if got != want:
        sys.exit(f"native-ui if check failed ({label}): got={got}, want={want}, expr={expr!r}")

# the native UI gate in two halves: Linux runs verify-native-ui.sh's offline steps whenever macOS runs the rest
m_off = re.search(r"(?m)^  native-ui-offline:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_off or "        run: bash ui/scripts/verify-native-ui.sh --offline-only\n" not in m_off.group("body"):
    sys.exit("ci.yml native-ui-offline must run bash ui/scripts/verify-native-ui.sh --offline-only")
off_steps = re.split(r"(?m)^      - ", m_off.group("body"))[1:]
if "    runs-on: ubuntu-latest\n" not in m_off.group("body") or any(
    "continue-on-error" in step and "ci-prune-caches.sh" not in step for step in off_steps
):
    sys.exit("ci.yml native-ui-offline must run on ubuntu-latest and stop on a failure")
if "          bash ui/scripts/verify-native-ui.sh --macos-only\n" not in m_mac.group("body"):
    sys.exit("ci.yml native-ui must run bash ui/scripts/verify-native-ui.sh --macos-only")
# ...and on pull requests too, where native-ui does not: the offline half is one cheap Linux runner
m_off_if = re.search(r"(?m)^    if:\s*(.+)$", m_off.group("body"))
off_expr = m_off_if and m_off_if.group(1).strip()
if off_expr != "needs.changes.outputs.ui_offline == 'true' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'native-ui-offline')":
    sys.exit(f"ci.yml native-ui-offline must run whenever ui_offline changed, pull requests included: {off_expr!r}")
for label, ui, ev, draft, _mac_pr, want in cases:
    if want and not eval_gh_if(off_expr, ui, ev, draft):
        sys.exit(f"ci.yml native-ui-offline must run whenever native-ui does ({label})")

m_win = re.search(r"(?m)^  native-ui-win:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_win or "if: needs.changes.outputs.ui_win == 'true'" not in m_win.group("body"):
    sys.exit("ci.yml native-ui-win must keep if: needs.changes.outputs.ui_win == 'true'")

m_win_if = re.search(r"(?m)^    if:\s*(.+)$", m_win.group("body"))
win_expr = m_win_if and m_win_if.group(1).strip()
for label, ui, ev, win_pr, only_job, want in (
    ("PR non-Win UI skips native-ui-win", True, "pull_request", False, "", False),
    ("PR Win UI runs native-ui-win", True, "pull_request", True, "", True),
    ("PR ui=false skips native-ui-win", False, "pull_request", True, "", False),
    ("merge_group ui=true runs native-ui-win", True, "merge_group", False, "", True),
    ("push ui=true runs native-ui-win", True, "push", False, "", True),
    ("dispatch full runs native-ui-win", True, "workflow_dispatch", True, "", True),
    ("dispatch only native-ui-win runs", True, "workflow_dispatch", True, "native-ui-win", True),
    ("dispatch only browser-win runs native-ui-win", True, "workflow_dispatch", True, "browser-win", True),
    ("dispatch only updater-win-sfx skips native-ui-win", True, "workflow_dispatch", True, "updater-win-sfx", False),
):
    got = eval_gh_if(win_expr, ui, ev, False, ui_win_pr=win_pr, only_job=only_job)
    if got != want:
        sys.exit(f"native-ui-win if check failed ({label}): got={got}, want={want}, expr={win_expr!r}")
if "python -X utf8 ui/scripts/run_win_ci.py --windows-only\n" not in m_win["body"]:
    sys.exit("Windows-only selection requires the full Linux offline suite on the same UI changes")

for slot, native in (("win", m_win), ("macos", m_mac)):
    body = native["body"]
    tc = slot.upper() + "_TC_ID"
    prefix = ("zan-" + slot + "-reach-v1-${{ env." + tc + " }}-"
              "${{ needs.changes.outputs.pion_rev }}-${{ needs.changes.outputs.invar_rev }}-"
              "${{ needs.changes.outputs.reach_hash }}-")
    steps = body.split("\n      - name: ")
    restore, = [step for step in steps if "id: reach\n" in step]
    save, = [step for step in steps if "id: reach-save\n" in step]
    overlap_ids = ("id: reach\n", "id: pion-cas\n", "id: cpp-cas\n") if slot == "win" else ("id: reach\n", "id: cpp-cas\n")
    if ("uses: actions/cache/restore@v4" not in restore
            or re.findall(r"(?m)^          key: (.+)$", restore) != [prefix + "${{ github.sha }}"]
            or re.findall(r"(?m)^          restore-keys: (.+)$", restore) != ["|"]
            or re.findall(r"(?m)^          restore-keys: \|\n((?:           .*(?:\n|$))+)", restore)
            != ["            " + prefix + "\n"]
            or not body.index(tc + "=") < body.index("id: checkout-bg\n") < min(body.index(x) for x in overlap_ids)
            or not max(body.index(x) for x in overlap_ids) < body.index("id: checkout-join\n") < body.index("id: native-deps\n") < body.index("ZAN_REACH_DIR:") < body.index("id: reach-save")
            or "if: github.ref == 'refs/heads/main' && steps.reach.outputs.cache-hit != 'true'\n" not in save
            or "github.event_name == 'push'" in save
            or "uses: actions/cache/save@v4" not in save
            or "key: ${{ steps.reach.outputs.cache-primary-key }}" not in save
            or "steps.reach-save.outcome == 'success'" not in body
            or '"zan-' + slot + '-reach-v1-${' + tc + '}-"' not in body
            # Linux saves the merge queue's snapshot too: one literal path, archived for every OS.
            or any(f"          path: .cache/zan-reach-{slot}\n          enableCrossOsArchive: true\n" not in s for s in (restore, save))
            or not re.search(r"(?m)^          ZAN_REACH_DIR: \$\{\{ github\.workspace \}\}[/\\]\.cache[/\\]zan-reach-" + slot + "$", body)):
        sys.exit(f"{slot}: reach snapshots must stay within one toolchain and lock set, overlap checkout safely, and save on main runs")
    # The merge queue hands main the snapshot of a run that ran tests, and writes no cache.
    upload, = [step for step in steps if "name: zan-reach-" in step]
    if (f"        if: github.event_name == 'merge_group' && hashFiles('.cache/zan-reach-{slot}/*.ran') != ''\n" not in upload
            or "uses: actions/upload-artifact@v4\n" not in upload
            or f"          name: zan-reach-{slot}-${{{{ env.{tc} }}}}\n          path: .cache/zan-reach-{slot}/\n" not in upload
            or "          include-hidden-files: true\n" not in upload or "          retention-days: 1\n" not in upload
            or "          ZAN_REACH_MARK_RAN: ${{ github.event_name == 'merge_group' && '1' || '0' }}\n" not in body
            or not body.index("ZAN_REACH_DIR:") < body.index(upload)):
        sys.exit(f"{slot}: only a merge group that ran tests may upload its reach snapshot, for one day")

if "      leak_long: ${{ steps.filter.outputs.leak_long }}\n" not in text:
    sys.exit("ci.yml changes job must output leak_long from the classifier step")
if "          ZAN_LEAK_LONG: ${{ needs.changes.outputs.leak_long == 'true' && '1' || '0' }}\n" not in m_mac.group("body"):
    sys.exit("ci.yml native-ui must pass ZAN_LEAK_LONG from needs.changes.outputs.leak_long to verify-native-ui.sh")

m_upd = re.search(r"(?m)^  updater:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_upd or "ui/scripts/updater_wire_parity_test.py" not in m_upd.group("body"):
    sys.exit("ci.yml updater job must run ui/scripts/updater_wire_parity_test.py")
RELEASE_PY = "start_suite release-py nice -n 5 python3 -B -m unittest discover -s scripts/release -p 'test_*.py' -v"


def has_release_py_suite(body):
    lines = [line.strip() for line in body.splitlines()]
    waits = [i for i, line in enumerate(lines) if line == "wait_suites"]
    return bool(waits) and RELEASE_PY in lines[:waits[-1]]


for bad in ("  # " + RELEASE_PY + "\n  wait_suites\n", "  echo " + RELEASE_PY + "\n  wait_suites\n",
            "  wait_suites\n  " + RELEASE_PY + "\n"):
    if has_release_py_suite(bad):
        sys.exit(f"has_release_py_suite accepts {bad!r}")
if not has_release_py_suite("  " + RELEASE_PY + "\n  wait_suites\n"):
    sys.exit("has_release_py_suite rejects the release-py suite")
if not has_release_py_suite(m_upd.group("body")):
    sys.exit("ci.yml updater job must start the release-py suite (every scripts/release/test_*.py) before its last wait_suites")

# updater_win and browser reach what they switch on. pr-redlines.yml runs this file on every pull request, merge group
# and push to main (sections 13 and 14 count on that: a change to what reads a file starts no other job that runs
# them), and the changes job on the other two events. packaging.test.mjs holds pr-redlines.yml to that, and the rule on
# the updater job below keeps packaging.test.mjs running.
if "      updater_win: ${{ steps.filter.outputs.updater_win }}\n" not in text:
    sys.exit("ci.yml changes job must output updater_win from the classifier step")
m_changes = re.search(r"(?m)^  changes:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
# The whole step, word for word: the two events pr-redlines.yml does not run on, and no other condition.
held_step = ("      - name: Hold the classifier to the repository\n"
             "        if: github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'\n"
             "        run: bash .github/scripts/test-classify-ci-changes.sh\n"
             "      - ")
classify_step = "        run: bash .github/scripts/classify-ci-changes.sh\n"
if not m_changes or not 0 <= m_changes.group("body").find(held_step) < m_changes.group("body").find(classify_step):
    sys.exit("ci.yml changes job must run test-classify-ci-changes.sh on schedule and workflow_dispatch, before it classifies")
# Except the two cache saves of the merge queue's reach snapshots, after the classifier: a missing one is no failure.
changes_steps = m_changes.group("body").split("\n      - ")
mq_saves = [s for s in changes_steps if "uses: actions/cache" in s]
for slot, save in zip(("macos", "win"), mq_saves):
    # The whole step but its name and comment lines, so nothing after a comment escapes.
    if "\n".join(line for line in save.split("\n")[1:] if line.strip() and not line.lstrip().startswith("#")) != (
            f"        if: github.ref == 'refs/heads/main' && steps.mq-reach.outputs.{slot}_key != ''\n"
            "        uses: actions/cache/save@v4\n"
            "        with:\n"
            f"          path: .cache/zan-reach-{slot}\n"
            f"          key: ${{{{ steps.mq-reach.outputs.{slot}_key }}}}\n"
            "          enableCrossOsArchive: true"):
        sys.exit(f"ci.yml changes must save the merge queue's {slot} reach snapshot on main only, restorable on its OS")
if len(mq_saves) != 2 or not (m_changes.group("body").find(classify_step)
                              < m_changes.group("body").find("run: python3 -I -B .github/scripts/mq-reach-snapshots.py\n")
                              < m_changes.group("body").find(mq_saves[0])):
    sys.exit("ci.yml changes must fetch and then save the merge queue's reach snapshots after it classifies")
held = "\n      - ".join(s for s in changes_steps if s not in mq_saves and f"      - {s}\n      - " != held_step)
if re.search(r"(?m)^ +if:(?!\s*always\(\)\s*$)", held) or "continue-on-error" in held:
    sys.exit("ci.yml changes job and its steps must run unconditionally and stop on a failure")
if "    if: needs.changes.outputs.updater == 'true' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'updater')\n" not in m_upd.group("body"):
    sys.exit("ci.yml updater must keep if: needs.changes.outputs.updater == 'true' (with workflow_dispatch only_job gate)")
# Neither file can be dropped alone: this one says so when packaging.test.mjs goes, and packaging.test.mjs when this goes.
# The step that runs it is a name, an env and a run block: no if:, continue-on-error or anything else, nor on the job.
if re.search(r"(?m)^    continue-on-error:", m_upd.group("body")) or not re.search(
                 r"(?m)^      - name: [^\n]*\n        env:\n(?:          .*\n)+        run: \|\n(?:          .*\n|\n)*"
                 r"          node_tests\(\) \{\n(?:            .*\n|\n)*"
                 r"            start_suite packaging nice -n 5 node --test scripts/release/packaging\.test\.mjs\n"
                 r"(?:            .*\n|\n)*            wait_suites\n          \}\n(?:          .*\n|\n)*"
                 r"          start_suite node-scripts node_tests\n(?:          .*\n|\n)*          wait_suites\n\n*(?=      - )", m_upd.group("body")):
    sys.exit("ci.yml updater job must run packaging.test.mjs in a step that always runs and fails with it: it holds pr-redlines.yml to running this file")
m_upd_win = re.search(r"(?m)^  updater-win:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_upd_win or "    if: needs.changes.outputs.updater_win == 'true' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'updater-win')\n" not in m_upd_win.group("body"):
    sys.exit("ci.yml updater-win must require updater_win including on pull requests (with workflow_dispatch only_job gate)")

smoke = text.split("\n  win-installer-smoke:\n", 1)[-1]
smoke = re.split(r"(?m)^  [\w-]+:", smoke, maxsplit=1)[0]
if "    if: needs.changes.outputs.installer == 'true' && github.event_name != 'pull_request' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'win-installer-smoke')\n" not in smoke:
    sys.exit("win-installer-smoke must stay non-PR")
# The updater is Pion: no job sets up Go, and nothing builds or tests with it.
if re.search(r"setup-go|\bgo (?:build|test|vet|run)\b", text):
    sys.exit("ci.yml must not set up or run Go")

m_upd_win_sfx = re.search(r"(?m)^  updater-win-sfx:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if "      updater_win_sfx: ${{ steps.filter.outputs.updater_win_sfx }}\n" not in text:
    sys.exit("ci.yml changes job must output updater_win_sfx")
if "      updater_win_sfx_pr: ${{ steps.filter.outputs.updater_win_sfx_pr }}\n" not in text:
    sys.exit("ci.yml changes job must output updater_win_sfx_pr")
if "      ui_mac_pr: ${{ steps.filter.outputs.ui_mac_pr }}\n" not in text:
    sys.exit("ci.yml changes job must output ui_mac_pr")
if not m_upd_win_sfx or "    if: needs.changes.outputs.updater_win_sfx == 'true' && (github.event_name != 'pull_request' || needs.changes.outputs.updater_win_sfx_pr == 'true') && github.event_name != 'schedule' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'updater-win-sfx')\n" not in m_upd_win_sfx.group("body"):
    sys.exit("ci.yml updater-win-sfx must require updater_win_sfx, allow PR when updater_win_sfx_pr is true, and exclude schedules")
m_sfx_if = re.search(r"(?m)^    if:\s*(.+)$", m_upd_win_sfx.group("body"))
sfx_expr = m_sfx_if and m_sfx_if.group(1).strip()
for label, sfx, ev, sfx_pr, only_job, want in (
    ("PR non-SFX updater skips updater-win-sfx", True, "pull_request", False, "", False),
    ("PR SFX/deps runs updater-win-sfx", True, "pull_request", True, "", True),
    ("PR sfx=false skips updater-win-sfx", False, "pull_request", True, "", False),
    ("merge_group sfx=true runs updater-win-sfx", True, "merge_group", False, "", True),
    ("schedule skips updater-win-sfx", True, "schedule", True, "", False),
    ("dispatch only updater-win-sfx runs", True, "workflow_dispatch", True, "updater-win-sfx", True),
):
    got = eval_gh_if(sfx_expr, False, ev, False, updater_win_sfx=sfx, updater_win_sfx_pr=sfx_pr, only_job=only_job)
    if got != want:
        sys.exit(f"updater-win-sfx if check failed ({label}): got={got}, want={want}, expr={sfx_expr!r}")
for job, m_job, platform, lib in (("native-ui", m_mac, "darwin-arm64", "browser-mac/"),
                                  ("native-ui-win", m_win, "win32-x64", "browser-win/")):
    body = m_job.group("body")
    upload = ("      - name: Upload browser candidate\n        id: candidate\n"
              "        if: needs.changes.outputs.browser == 'true'\n        uses: actions/upload-artifact@v4\n"
              "        with:\n          name: zan-browser-" + platform + "-attempt-${{ github.run_attempt }}\n"
              f"          path: ui/out/{lib}\n          if-no-files-found: error\n")
    if body.count(upload) != 1 or "./.github/actions/real-browser" in body:
        sys.exit(f"ci.yml {job} must upload the tested candidate for both desktops")

if "python3 ui/scripts/real_browser/mac_candidate.py --stage" not in m_mac.group("body") or "path: ui/out/trace-mac/" not in m_mac.group("body"):
    sys.exit("macOS candidates must pair each UI library with the pinned GPU ABI")
if "python -X utf8 ui/scripts/real_browser/win_candidate.py --stage" not in m_win.group("body") or "path: ui/out/trace-win/" not in m_win.group("body"):
    sys.exit("Windows candidates must pair each UI library with the pinned GPU ABI")

# Both updater jobs build updater/pion from a rolling CAS of their own: restored before pionc runs, keyed by the
# toolchain id, the Pion pin and every updater/pion file, packed to what the run used, saved by main alone and pruned
# to main's newest 2 (pull requests and merge groups only list what main would delete)
def steps_of(body):
    return re.split(r"(?m)^      - ", body)[1:]

for job, m_job, slot, tc, sep, pionc in (
    ("updater", m_upd, "linux", "LINUX_TC_ID", "/", "check --locked --json updater/pion"),
    ("updater-win", m_upd_win, "win", "WIN_TC_ID", "\\", "check --locked --json updater/pion"),
):
    body = m_job.group("body")
    steps = steps_of(body)
    prefix = f"zan-{slot}-updater-pion-cas-v2-"
    slot_key = prefix + "${{ env." + tc + " }}-${{ steps.deps.outputs.pion_rev }}-"
    restore = [s for s in steps if "id: pion-cas\n" in s]
    if len(restore) != 1 or "uses: actions/cache/restore@v4\n" not in restore[0]:
        sys.exit(f"ci.yml {job} must restore its Pion CAS with actions/cache/restore (never actions/cache, which saves on pull requests)")
    want = (f"          path: ${{{{ runner.temp }}}}{sep}pion-cas\n"
            f"          key: {slot_key}${{{{ hashFiles('updater/pion/**') }}}}\n"
            f"          restore-keys: |\n            {slot_key}\n")
    if want not in restore[0]:
        sys.exit(f"ci.yml {job} Pion CAS must rotate on every updater/pion file and fall back to its own slot first")
    if "        id: deps\n" not in body or "pion_rev=${PION_REV}" not in body or f"{tc}=" not in body:
        sys.exit(f"ci.yml {job} must record pion_rev and {tc} before it restores its Pion CAS")
    if re.search(r"actions/cache@v", body):
        sys.exit(f"ci.yml {job} must not use actions/cache (it saves on pull requests)")
    uses = [i for i, s in enumerate(steps) if pionc in s]
    if len(uses) != 1 or steps.index(restore[0]) > uses[0] or "PION_CACHE_DIR" not in steps[uses[0]]:
        sys.exit(f"ci.yml {job} must run pionc with PION_CACHE_DIR on the restored CAS")
    pack = [s for s in steps if "id: pion-cas-pack\n" in s]
    save = [s for s in steps if "id: pion-cas-save\n" in s]
    if len(pack) != 1 or len(save) != 1 or not uses[0] < steps.index(pack[0]) < steps.index(save[0]):
        sys.exit(f"ci.yml {job} must pack its Pion CAS after pionc ran and before main saves it")
    if ("cache pack-ci --cache-dir" not in pack[0] or "--drop-ssa --drop-testbin" not in pack[0]
            or "--locks updater/pion/pion.toml --used-since" not in pack[0]
            or "        if: steps.pion-cas.outputs.cache-hit != 'true'\n" not in pack[0]
            or "        continue-on-error: ${{ github.ref == 'refs/heads/main' }}\n" not in pack[0]):
        sys.exit(f"ci.yml {job} must pack to updater/pion's locked revisions and this run's working set, failing pull requests")
    if ("        if: github.ref == 'refs/heads/main' && steps.pion-cas.outputs.cache-hit != 'true' && steps.pion-cas-pack.outcome == 'success'\n" not in save[0]
            or "        uses: actions/cache/save@v4\n" not in save[0]
            or "          key: ${{ steps.pion-cas.outputs.cache-primary-key }}\n" not in save[0]):
        sys.exit(f"ci.yml {job} must save its packed Pion CAS on main only, under the key it restored")
    if job == "updater":
        prune = [s for s in steps if "sh .github/scripts/ci-prune-caches.sh" in s]
        if (len(prune) != 1 or f' 2 "{prefix}${{{tc}}}-"\n' not in prune[0]
                or "        if: steps.pion-cas-save.outcome == 'success'\n" not in prune[0]
                or "github.event_name" in prune[0] or "PRUNE_DRY_RUN" in prune[0]):
            sys.exit(f"ci.yml {job} must prune its Pion CAS slot to main's newest 2 only after main saved it")
    else:
        prune_out = [s for s in steps if "id: prune-out\n" in s]
        if (len(prune_out) != 1 or f"{prefix}${{{tc}}}-" not in prune_out[0]
                or "        if: steps.pion-cas-save.outcome == 'success'\n" not in prune_out[0]
                or "sh .github/scripts/ci-prune-caches.sh" in body
                or "actions: write" in body):
            sys.exit(f"ci.yml {job} must hand its saved Pion CAS prefix off to prune-caches without actions: write")

# every Pion CAS save in ci.yml is main's alone: a pull request or a merge group never writes a CAS snapshot
for m_save in re.finditer(r"(?m)^      - name: .*\n(?:        .*\n)*?        uses: actions/cache/save@v4\n(?:          .*\n)*", text):
    step = m_save.group(0)
    if "pion-cas" in step and "        if: github.ref == 'refs/heads/main' && " not in step:
        sys.exit(f"ci.yml saves a Pion CAS off main: {step.splitlines()[0].strip()}")
PY
PASS_COUNT=$((PASS_COUNT + 1))

# 13. The classifier's narrow arms held to the repository as it is. Each file the native library and its harnesses
#     include from engine/, each file the real browser cases read, and each file the Windows updater job reads from
#     outside its own trees must, changed alone, still switch on what uses it. pr-redlines.yml runs this file on every
#     pull request, merge group and push to main, so an arm gone stale fails the change that would have made it so.
cat > "${WORK}/held_scan.py" <<'PY'
"""Print `<output>\t<path>` for every file that what <output> switches on reads: held_scan.py <root> [--repository]."""
import ast, posixpath, re, shlex, subprocess, sys

root = sys.argv[1]
listed = subprocess.run(["git", "-C", root, "ls-files", "-z"], check=True, capture_output=True).stdout
tracked = {p for p in listed.decode("utf-8").split("\0") if p}
dirs = {p[:i] for p in tracked for i, c in enumerate(p) if c == "/"}

def text(path):
    try:
        with open(posixpath.join(root, path), encoding="utf-8") as f:
            return f.read()
    except (OSError, UnicodeDecodeError):
        return ""

def slashed(s):
    return re.sub(r"/+", "/", s.replace("\\", "/"))

def known(s, base):
    """The file or directory that a path names, read from the root or from beside the file that names it."""
    s = slashed(s)
    found = set()
    if not s:
        return found
    for t in (re.sub(r"^(?:\.{1,2}/)+", "", s), posixpath.normpath(posixpath.join(posixpath.dirname(base), s))):
        t = t.strip("/")
        if t in tracked:
            found.add(t)
        elif t in dirs:
            found.add(t + "/a-file-of-this-directory")
    return found

def spelled(s):
    """Repository paths spelled out anywhere in a text, in a comment as much as in code."""
    found = set()
    for token in re.findall(r"(?:engine|ui|scripts|updater|installer)/[\w./-]*|engine-manifest\.json", slashed(s)):
        token = token.rstrip("./")
        if token in tracked:
            found.add(token)
        elif token in dirs:
            found.add(token + "/a-file-of-this-directory")
    return found

LITERAL = r"""(?:"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*')"""
JOINED = re.compile(LITERAL + r"(?:[\s)]*[,/][\s(]*" + LITERAL + r")+")
JOINS = re.compile(r"\b(?:Join|join|resolve|relative|Path|PurePath|PurePosixPath|PureWindowsPath|URL)\s*\(|\bJoin-Path\b")
DYNAMIC_MODULES = {"importlib", "runpy", "imp", "pkgutil", "zipimport"}
DYNAMIC_NAMES = {"__import__", "exec", "eval", "execfile"}

def arguments(body, start):
    """What follows a join: its parentheses' contents, or with none (Join-Path) the rest of its line."""
    if body[start - 1] != "(":
        end = body.find("\n", start)
        return body[start:end if end >= 0 else len(body)]
    depth, i = 1, start
    while i < len(body) and depth:
        depth += {"(": 1, ")": -1}.get(body[i], 0)
        i += 1
    return body[start:i - 1]

# Resolve imports by every possible sys.path suffix once per scan. Keep
# all matches when different directories contain the same module.
by_suffix = {}
for path in tracked:
    if path.endswith(".py"):
        parts = path.split("/")
        for i in range(len(parts)):
            by_suffix.setdefault("/".join(parts[i:]), set()).add(path)

def modules(path, body):
    """The repository's own modules that a Python file imports, wherever its sys.path may find them."""
    try:
        tree = ast.parse(body)
    except SyntaxError as error:
        sys.exit(f"{path} cannot be parsed, so what it imports cannot be told: {error}")
    names = set()
    for node in ast.walk(tree):  # the code as parsed: a comment or a string that says importlib imports nothing
        if isinstance(node, ast.Import):
            names |= {alias.name for alias in node.names}
        elif isinstance(node, ast.ImportFrom):
            names.add(node.module or "")
            names |= {f"{node.module or ''}.{alias.name}".strip(".") for alias in node.names}
        used = getattr(node, "id", None) or getattr(node, "attr", None)  # exec, builtins.exec, x.__import__
        if isinstance(node, ast.ImportFrom):  # from builtins import __import__ as load
            used = next((alias.name for alias in node.names if alias.name in DYNAMIC_NAMES), None)
        elif isinstance(node, ast.Attribute) and used != "__import__":
            used = used if getattr(node.value, "id", "") in ("builtins", "__builtins__") else None
        if used in DYNAMIC_NAMES:
            sys.exit(f"{path} uses {used}, which imports or runs code by a computed name")
    if DYNAMIC_MODULES & {name.split(".")[0] for name in names}:
        sys.exit(f"{path} imports import machinery, which imports by a computed name this scan cannot follow")
    found = set()
    for name in filter(None, names):
        for suffix in (name.replace(".", "/") + ".py", name.replace(".", "/") + "/__init__.py"):
            found.update(by_suffix.get(suffix, ()))
    return found

def named(path):
    """Every repository file and directory that a file names: spelled out, joined from pieces, or imported."""
    body = text(path)
    # Compiler search paths do not read whole trees. Follow the native
    # includes below, including the remote entry point and the GPU shim.
    if path == "ui/scripts/build-mac-remote.sh":
        body = re.sub(r"(?<!\S)-Iengine/overlay(?:/chrome/browser/ui/zan)?(?=\s|$)", "", body)
    if path in ("ui/packages/zan_shell/pion.toml", "ui/scripts/build-win-remote.py"):
        body = re.sub(r'"-I\.\./\.\./\.\./engine/overlay(?:/chrome/browser/ui/zan)?"', '""', body)
    if path == "ui/scripts/cpp_host_harness.py":
        # build-mac-remote.sh invokes only `--cas-compile`; OVERLAY_DIR is a default include path for host tests.
        body = re.sub(r'^OVERLAY_DIR = REPO_ROOT / "engine/overlay"$', "", body, flags=re.M)
    found = spelled(body)
    literals = lambda s: [m[1:-1] for m in re.findall(LITERAL, s)]
    for run in JOINED.finditer(body):  # "..", "engine", "VERSION" and Path("engine") / "VERSION" alike
        joined = "/".join(literals(run.group(0)))
        found |= spelled(joined) | known(joined, path)
    for join in JOINS.finditer(body):  # one piece among variables: Join(root, "engine", name)
        for piece in literals(arguments(body, join.end())):
            found |= known(piece, path)
    for literal in literals(body):  # "./sibling.mjs", "../../scripts/release/x.mjs"
        if literal.startswith(("./", "../", ".\\", "..\\")):
            found |= known(literal, path)
    if path.endswith(".py"):
        found |= modules(path, body)
    return found

def reach(roots, unread=()):
    """Everything read from the roots on; unread holds (file, tree) pairs for a tree that file names but leaves alone."""
    seen, todo = set(), set(roots)
    while todo:
        path = todo.pop()
        if path not in seen:
            seen.add(path)
            if path in tracked and not path.endswith(".md"):  # documentation names files without reading them
                left = tuple(tree for by, tree in unread if by == path)
                todo |= {name for name in named(path) if not name.startswith(left)} - seen
    return seen

# the native library and its harnesses: C-family sources of ui/packages and beside the runners (the offline tests
# compile engine source on purpose and are no part of either). A header is found by its name, whichever brackets
# include it and whatever directory the compiler is given.
engine_by_name = {}
for p in tracked:
    if p.startswith("engine/"):
        engine_by_name.setdefault(posixpath.basename(p), set()).add(p)

def engine_includes(path):
    found = set()
    for rest in re.findall(r"(?m)^[ \t]*#[ \t]*(?:include|include_next|import)\b[ \t]*(.*)$", text(path)):
        match = re.match(r'"([^"]+)"|<([^>]+)>', rest)
        if not match:
            sys.exit(f"{path} includes `{rest.strip()}`, a name this scan cannot read")
        found |= engine_by_name.get(posixpath.basename(slashed(match.group(1) or match.group(2))), set())
    return found

c_family = (".c", ".h", ".m", ".mm", ".cc", ".cpp", ".hpp")
native = [
    p for p in tracked
    if p.endswith(c_family)
    and (p.startswith(("ui/packages/", "ui/native/")) or (posixpath.dirname(p) == "ui/scripts" and "_test." not in p))
]
included, todo = set(), set().union(*map(engine_includes, native))
while todo:
    header = todo.pop()
    if header not in included:
        included.add(header)
        todo |= engine_includes(header) - included

browser_roots = {p for p in tracked if p.startswith(("ui/scripts/real_browser/", ".github/actions/real-browser/"))}
own = ("updater/", "installer/", "scripts/release/")
updater_win_roots = {p for p in tracked if p.startswith("updater/") and p.endswith((".pion", "/pion.toml"))}
updater_win_roots.add("scripts/release/test-win-machine-installer.ps1")

# sync-engine.mjs builds the release tool from updater/ to apply a delta and for nothing else, and the real browser cases
# sync with --no-delta: updater/ is theirs to leave alone only while a line that runs it is found, in whatever file
# of theirs it is (the action, a script the action runs), and every such line says --no-delta.
SYNC = "engine/scripts/sync-engine.mjs"

_SYNC_BOOL_FLAGS = frozenset(("--no-delta",))
_SYNC_VALUE_FLAGS = frozenset(("--manifest", "--engine-dir", "--platform"))
_BAD_SHELL_CHARS = set("`,[]()")

def _is_safe_sync_value(val, raw_val):
    if not val or not raw_val:
        return False
    if val.startswith("-") or raw_val.lstrip("\"'").startswith("-"):
        return False
    if "$(" in raw_val or "${" in raw_val or "`" in raw_val or any(ch in raw_val for ch in ",[]()\\"):
        return False
    if "$" in raw_val:
        if not ((raw_val.startswith('"') and raw_val.endswith('"')) or (raw_val.startswith("'") and raw_val.endswith("'"))):
            return False
    return True

def _is_clean_non_dev_sync(line, runs, words, arguments):
    if len(runs) != 1 or line.rstrip().endswith("\\"):
        return False
    script_word = words[runs[0]]
    if not script_word.endswith("sync-engine.mjs") or any(ch in script_word for ch in ",[]()=$"):
        return False
    try:
        raw_lex = shlex.shlex(line, posix=False, punctuation_chars=True)
        raw_lex.whitespace_split = True
        raw_words = list(raw_lex)
    except ValueError:
        return False
    if len(raw_words) != len(words):
        return False
    if runs[0] == 0 or raw_words[runs[0] - 1] != "node":
        return False
    if any(ch in raw_words[runs[0]] for ch in "$="):
        return False
    if any("<" in w or ">" in w for w in raw_words[runs[0]:]):
        return False
    raw_arguments = raw_words[runs[0] + 1 : runs[0] + 1 + len(arguments)]
    i = 0
    while i < len(arguments):
        tok, raw_tok = arguments[i], raw_arguments[i]
        if "$(" in raw_tok or any(ch in raw_tok for ch in _BAD_SHELL_CHARS) or raw_tok == "\\":
            return False
        if tok in _SYNC_BOOL_FLAGS:
            if "$" in raw_tok:
                return False
            i += 1
        elif tok in _SYNC_VALUE_FLAGS:
            if "$" in raw_tok or i + 1 >= len(arguments):
                return False
            if not _is_safe_sync_value(arguments[i + 1], raw_arguments[i + 1]):
                return False
            i += 2
        elif "=" in tok and "=" in raw_tok:
            flag, val = tok.split("=", 1)
            raw_flag, raw_val = raw_tok.split("=", 1)
            if flag not in _SYNC_VALUE_FLAGS or "$" in raw_flag:
                return False
            if raw_tok.startswith('"') and raw_tok.endswith('"') and not raw_val.startswith('"'):
                raw_val = '"' + raw_val
            elif raw_tok.startswith("'") and raw_tok.endswith("'") and not raw_val.startswith("'"):
                raw_val = "'" + raw_val
            if not _is_safe_sync_value(val, raw_val):
                return False
            i += 1
        else:
            return False
    return True

def sync_line(lines, line_idx, rel_path):
    """None for a line that runs no sync (a comment may name it), else (no_delta, no_dev) for one sync call."""
    line = lines[line_idx]
    if rel_path.endswith((".yml", ".yaml")):
        cur_indent = len(line) - len(line.lstrip(" "))
        for j in range(line_idx - 1, -1, -1):
            prev = lines[j]
            if not prev.strip():
                continue
            prev_indent = len(prev) - len(prev.lstrip(" "))
            if prev_indent < cur_indent:
                if prev.rstrip().endswith((">", ">-", ">+")):
                    return (False, False)
                break
    try:
        words = shlex.shlex(line, posix=True, punctuation_chars=True)  # a shell's words: comments off, operators apart
        words.whitespace_split = True
        words = list(words)
    except ValueError:
        return (False, False)  # a quote left open: not a line whose words can be told
    runs = [i for i, word in enumerate(words) if "sync-engine.mjs" in word]
    if not runs:
        return None
    arguments = words[runs[0] + 1:]
    for i, word in enumerate(arguments):  # its own arguments end where an operator starts the next command
        if word and not word.strip(";&|()<>"):
            arguments = arguments[:i]
            break
    return (len(runs) == 1 and "--no-delta" in arguments, _is_clean_non_dev_sync(line, runs, words, arguments))

syncs = []
for p in reach(browser_roots, [(SYNC, "")]):
    if p in tracked and p != SYNC and not p.endswith(".md"):
        file_lines = text(p).splitlines()
        for idx, line in enumerate(file_lines):
            if "sync-engine.mjs" in line:
                said = sync_line(file_lines, idx, p)
                if said is not None:
                    syncs.append(said)
unread_sync = []
if syncs and all(nd for nd, _ in syncs):
    unread_sync.append((SYNC, "updater/"))
if syncs and all(nv for _, nv in syncs):
    unread_sync.append((SYNC, "engine/scripts/engine-build-id.mjs"))
    unread_sync.append((SYNC, "engine/scripts/ensure-mac-host.mjs"))

held = {("browser", p) for p in included | reach(browser_roots, unread_sync)}
held |= {("updater_win", p) for p in reach(updater_win_roots) if not p.startswith(own)}
if "--repository" in sys.argv[2:]:  # the scan itself, held to what is known to be read today
    for must in (
        "engine/overlay/chrome/browser/ui/zan/zan_remote_api.h", "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h",
        "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h", "engine/VERSION", "engine-manifest.json",
        "engine/scripts/sync-engine.mjs", "engine/scripts/e2e-real-engine.mjs", "scripts/release/native-host-check.mjs",
    ):
        if ("browser", must) not in held:
            sys.exit(f"the scan of what the native UI and the real browser cases read no longer finds {must}")
    if "scripts/release/package-win-sfx.mjs" not in reach(updater_win_roots):
        sys.exit("the scan of what the Windows updater job reads no longer finds scripts/release/package-win-sfx.mjs")
for key, path in sorted(held):
    if not path.endswith(".md"):  # documentation switches nothing on, wherever it is
        print(f"{key}\t{path}")
PY
python3 "${WORK}/held_scan.py" "${ROOT}" --repository > "${WORK}/held.txt"
HELD_COUNT=0
while IFS=$'\t' read -r HELD_KEY HELD_PATH; do
  HEAD="$(commit_paths "${HELD_PATH}")"
  HELD_OUT="$(EVENT_NAME=pull_request PR_BASE_SHA="${BASE_SHA}" PUSH_BEFORE_SHA="" HEAD_SHA="${HEAD}" REPO_DIR="${REPO}" \
    GITHUB_OUTPUT="" bash "${SCRIPT}" 2>/dev/null)"
  if [[ $'\n'"$HELD_OUT"$'\n' != *$'\n'"${HELD_KEY}=true"$'\n'* ]]; then
    fail "${HELD_PATH} is read by what ${HELD_KEY} switches on, but a change to it alone leaves ${HELD_KEY} off:
${HELD_OUT}"
  fi
  HELD_COUNT=$((HELD_COUNT + 1))
done < "${WORK}/held.txt"
PASS_COUNT=$((PASS_COUNT + HELD_COUNT))

# 14. The scan of section 13 held to the ways a file gets read, on a repository made for it: a header in angle
#     brackets and one reached through another, a Python module imported by name, and a path put together from
#     pieces (in Go, Python, JavaScript and PowerShell) are each found; what the scan cannot follow stops it.
SCAN="${WORK}/scan"
mkdir -p "${SCAN}"
git -C "${SCAN}" init -q
scan_file() { # <path> <line>...
  local rel="$1"
  shift
  mkdir -p "${SCAN}/$(dirname -- "${rel}")"
  printf '%s\n' "$@" > "${SCAN}/${rel}"
  git -C "${SCAN}" add -- "${rel}"
}
ZAN_DIR=engine/overlay/chrome/browser/ui/zan
for REL in engine/VERSION engine-manifest.json "${ZAN_DIR}/zan_invar_abi.h" "${ZAN_DIR}/zan_angle.h" "${ZAN_DIR}/zan_inner.h" \
  "${ZAN_DIR}/zan_unused.h" "${ZAN_DIR}/zan_pieces.cc" "${ZAN_DIR}/zan_slash.cc" engine/scripts/apply-patches.mjs \
  engine/scripts/engine-build-id.mjs engine/scripts/ensure-mac-host.mjs \
  engine/scripts/tool.mjs engine/gn/win.gn ui/deps.env ui/scripts/by_name_test.py ui/scripts/by_from_test.py \
  ui/scripts/pkg/__init__.py ui/scripts/unread_test.py scripts/release/package-win-sfx.mjs updater/pion/pion.toml; do
  scan_file "${REL}" "fixture"
done
scan_file "${ZAN_DIR}/zan_quoted.h" '#include "zan_inner.h"'
scan_file ui/packages/zan_shell/src/zan_invar_bridge.c '#include <zan_angle.h>' '#  include "zan_quoted.h"' \
  '#import "zan_invar_abi.h"' '#include <stdint.h>'
scan_file ui/scripts/real_browser/userdata.py 'import os' 'import by_name_test as by_name' \
  'from by_from_test import value' 'from pkg import anything' 'from pathlib import Path' \
  'PIECES = Path("engine") / "overlay" / "chrome" / "browser" / "ui" / "zan" / "zan_pieces.cc"' \
  'SLASH = os.path.join("engine", "overlay/chrome/browser/ui/zan", "zan_slash.cc")' \
  'def under(name):' '    return os.path.join(os.getcwd(), "engine", "gn", name)' \
  '# importlib, __import__ and exec() said in a comment import nothing' \
  'NOTE = "nor does a string that says importlib.import_module(unread_test) or eval(x)"'
scan_file engine/scripts/e2e-real-engine.mjs 'import "./apply-patches.mjs";' \
  'const version = path.resolve(SCRIPT_DIR, "..", "VERSION");'
scan_file engine/scripts/sync-engine.mjs \
  'const pionDir = path.join(rootDir, "updater", "pion");' \
  'await import("./engine-build-id.mjs");' \
  'const hint = "node engine/scripts/ensure-mac-host.mjs --upload-r2";'
scan_file .github/actions/real-browser/action.yml 'run: node engine/scripts/e2e-real-engine.mjs && node engine/scripts/tool.mjs' \
  'run: node engine/scripts/sync-engine.mjs --platform "$platform" --no-delta'
scan_file updater/pion/src/paths_test.pion '///| reads beside the package' \
  'let version = path_join("..", "..", "..", "engine", "VERSION")' \
  'let engine = path_join("..", "..", "..", "engine")' \
  'fn under(name : String) -> String { path_join(path_join("..", "..", "..", "ui"), name) }' \
  'let scripts = path_join("..", "..", "..", "scripts")' \
  'let own = path_join("..", "..", "..", "scripts", "release", "package-win-sfx.mjs")'
scan_file scripts/release/test-win-machine-installer.ps1 '$manifest = Join-Path $repoRoot "engine-manifest.json"'
python3 "${WORK}/held_scan.py" "${SCAN}" > "${WORK}/scanned.txt"
SCAN_WANT="$(printf '%s\n' \
  "browser .github/actions/real-browser/action.yml" \
  "browser engine/VERSION" \
  "browser engine/a-file-of-this-directory" \
  "browser engine/gn/a-file-of-this-directory" \
  "browser ${ZAN_DIR}/zan_angle.h" \
  "browser ${ZAN_DIR}/zan_inner.h" \
  "browser ${ZAN_DIR}/zan_invar_abi.h" \
  "browser ${ZAN_DIR}/zan_pieces.cc" \
  "browser ${ZAN_DIR}/zan_quoted.h" \
  "browser ${ZAN_DIR}/zan_slash.cc" \
  "browser engine/scripts/apply-patches.mjs" \
  "browser engine/scripts/e2e-real-engine.mjs" \
  "browser engine/scripts/sync-engine.mjs" \
  "browser engine/scripts/tool.mjs" \
  "browser ui/scripts/by_from_test.py" \
  "browser ui/scripts/by_name_test.py" \
  "browser ui/scripts/pkg/__init__.py" \
  "browser ui/scripts/real_browser/userdata.py" \
  "updater_win engine-manifest.json" \
  "updater_win engine/VERSION" \
  "updater_win engine/a-file-of-this-directory" \
  "updater_win scripts/a-file-of-this-directory" \
  "updater_win ui/a-file-of-this-directory")"
SCAN_GOT="$(tr '\t' ' ' < "${WORK}/scanned.txt")"
if [[ "$(LC_ALL=C sort <<< "${SCAN_GOT}")" != "$(LC_ALL=C sort <<< "${SCAN_WANT}")" ]]; then
  fail "the scan of what is read finds, on its own fixture:
${SCAN_GOT}
want:
${SCAN_WANT}"
fi
PASS_COUNT=$((PASS_COUNT + 1))
scan_stops() { # <what must stop the scan> <path> <line>...: with that file added the scan fails and says so
  local text="$1" rel="$2" out rc=0
  shift
  scan_file "$@"
  out="$(python3 "${WORK}/held_scan.py" "${SCAN}" 2>&1 >/dev/null)" || rc=$?
  git -C "${SCAN}" rm -q -f -- "${rel}"
  if [[ "${rc}" -eq 0 || "${out}" != *"${text}"* ]]; then
    fail "the scan must stop on ${rel} with '${text}': it exited ${rc} saying: ${out}"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
scan_stops "a name this scan cannot read" ui/packages/zan_shell/src/computed.c '#include ZAN_HEADER_NAME'
scan_stops "cannot be parsed" ui/scripts/real_browser/broken.py 'def broken(:'
scan_stops "by a computed name" ui/scripts/real_browser/dynamic.py 'import importlib' 'importlib.import_module("by_name" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/dunder.py 'unread = __import__("unread" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/machinery.py 'from importlib import import_module as load'
scan_stops "by a computed name" ui/scripts/real_browser/builtin.py 'import builtins' 'load = builtins.__import__'
scan_stops "by a computed name" ui/scripts/real_browser/executed.py 'exec("import unread" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/renamed.py 'from builtins import __import__ as load' \
  'unread = load("unread" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/qualified.py 'import builtins' \
  'builtins.exec("import unread" + "_test")'
#     A sync without --no-delta applies a delta with the updater built from updater/, which the cases then read:
#     whether they run it themselves or through a script of theirs, and updater/ stays unread only while a line that
#     runs the sync is found and says --no-delta (no such line found is no reason to leave updater/ alone).
scan_reads_updater() { # <yes|no> <what the fixture is>
  local found=no
  if python3 "${WORK}/held_scan.py" "${SCAN}" | grep -qx $'browser\tupdater/a-file-of-this-directory'; then found=yes; fi
  if [[ "${found}" != "$1" ]]; then
    fail "with $2, that the real browser cases read updater/ must be $1: the scan says ${found}"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
scan_reads_updater no "the action syncing with --no-delta"
scan_file ui/scripts/real_browser/resync.py 'import subprocess' 'subprocess.run(["node", "engine/scripts/sync-engine.mjs"])'
scan_reads_updater yes "a second, direct sync without --no-delta"
git -C "${SCAN}" rm -q -f -- ui/scripts/real_browser/resync.py
ACTION_LINE='run: node engine/scripts/e2e-real-engine.mjs && node engine/scripts/tool.mjs'
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" 'run: bash ui/scripts/sync-browser-engine.sh "$platform"'
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1"'
scan_reads_updater yes "the only sync in a helper script, without --no-delta"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta'
scan_reads_updater no "the only sync in a helper script, with --no-delta"
scan_file ui/scripts/sync-browser-engine.sh 'node "$(dirname "$0")/../../engine/scripts/sync-engine.mjs" --platform "$1" \' '  --no-delta'
scan_reads_updater yes "a helper whose sync line does not itself say --no-delta"
#     --no-delta counts as a word the one sync on its line is passed: not in a comment, not as part of another word,
#     not passed to another command, and not to one of two syncs
SYNC_RUN='node engine/scripts/sync-engine.mjs --platform "$1"'
scan_file ui/scripts/sync-browser-engine.sh "${SYNC_RUN} # omit --no-delta for an incremental sync"
scan_reads_updater yes "--no-delta only in the comment after a helper's sync"
scan_file ui/scripts/sync-browser-engine.sh "${SYNC_RUN} --no-delta && node engine/scripts/sync-engine.mjs --platform other"
scan_reads_updater yes "two syncs on a line and --no-delta on one"
scan_file ui/scripts/sync-browser-engine.sh "${SYNC_RUN}; echo --no-delta"
scan_reads_updater yes "--no-delta passed to the command after the sync"
scan_file ui/scripts/sync-browser-engine.sh "${SYNC_RUN} --no-delta-later"
scan_reads_updater yes "--no-delta as the start of another word"
scan_file ui/scripts/sync-browser-engine.sh "${SYNC_RUN} '--no-delta' # full archive"
scan_reads_updater no "--no-delta quoted, with a comment after it"
scan_file ui/scripts/sync-browser-engine.sh '# sync-engine.mjs takes --platform' "${SYNC_RUN} --no-delta | tee sync.log"
scan_reads_updater no "a comment naming the sync beside one sync with --no-delta"
scan_file ui/scripts/sync-browser-engine.sh '# node engine/scripts/sync-engine.mjs --no-delta is run by something else'
scan_reads_updater yes "the sync named in a comment and no line found that runs it"
#     The --dev exclusion (engine-build-id.mjs / ensure-mac-host.mjs) is strictly fail-closed: only a clean
#     single-line shell call whose arguments are all whitelisted non---dev flags leaves them unread.
scan_reads_dev_tools() { # <yes|no> <what the fixture is>
  local out found_id=no found_host=no
  out="$(python3 "${WORK}/held_scan.py" "${SCAN}")"
  if grep -qx $'browser\tengine/scripts/engine-build-id.mjs' <<< "${out}"; then found_id=yes; fi
  if grep -qx $'browser\tengine/scripts/ensure-mac-host.mjs' <<< "${out}"; then found_host=yes; fi
  if [[ "${found_id}" != "$1" || "${found_host}" != "$1" ]]; then
    fail "with $2, that the real browser cases read engine-build-id.mjs / ensure-mac-host.mjs must be $1: got (${found_id}, ${found_host})"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta'
scan_reads_dev_tools no "a clean shell sync with --platform and --no-delta"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --manifest=engine-manifest.json --engine-dir=.engine --platform="$1" --no-delta # --dev'
scan_reads_dev_tools no "whitelisted = flags with --dev only in trailing comment"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta --dev'
scan_reads_dev_tools yes "explicit --dev flag"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta $SYNC_ARGS'
scan_reads_dev_tools yes "unquoted variable expansion \$SYNC_ARGS"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta "$SYNC_ARGS"'
scan_reads_dev_tools yes "quoted variable in flag position \"\$SYNC_ARGS\""
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform $PLATFORM --no-delta'
scan_reads_dev_tools yes "unquoted variable as flag value \$PLATFORM"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta \' '  --dev'
scan_reads_dev_tools yes "multiline backslash continuation hiding --dev"
scan_file ui/scripts/sync-browser-engine.sh '# node engine/scripts/sync-engine.mjs --platform "$1" --no-delta'
scan_reads_dev_tools yes "comment-only line with no real sync call"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta'
scan_file ui/scripts/real_browser/resync_dev.py 'import subprocess' 'subprocess.run(["node", "engine/scripts/sync-engine.mjs", "--dev"])'
scan_reads_dev_tools yes "Python subprocess.run array call with --dev"
scan_file ui/scripts/real_browser/resync_dev.py 'import subprocess' 'subprocess.run(["node", "engine/scripts/sync-engine.mjs", "--no-delta"])'
scan_reads_dev_tools yes "Python subprocess.run array call even without --dev (fail-closed)"
scan_file ui/scripts/real_browser/resync_dev.py 'import subprocess' 'SYNC = "engine/scripts/sync-engine.mjs"' 'subprocess.run(["node", SYNC, "--dev"])'
scan_reads_dev_tools yes "Python variable holding sync-engine.mjs path"
git -C "${SCAN}" rm -q -f -- ui/scripts/real_browser/resync_dev.py
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform --dev --no-delta'
scan_reads_dev_tools yes "flag-like value --dev passed to --platform"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta > sync.log --dev'
scan_reads_dev_tools yes "redirection hiding trailing --dev"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "${EXTRA:---dev}" --no-delta'
scan_reads_dev_tools yes "brace parameter expansion \${EXTRA:---dev}"
scan_file ui/scripts/sync-browser-engine.sh 'SYNC=engine/scripts/sync-engine.mjs' 'node "$SYNC" --dev'
scan_reads_dev_tools yes "shell variable assignment SYNC=engine/scripts/sync-engine.mjs"
git -C "${SCAN}" rm -q -f -- ui/scripts/sync-browser-engine.sh
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" \
  'run: >' \
  '  node engine/scripts/sync-engine.mjs --platform "$1" --no-delta' \
  '  --dev'
scan_reads_dev_tools yes "YAML folded block scalar run: > hiding --dev on next line"
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" \
  'run: node engine/scripts/sync-engine.mjs --platform "$platform" --no-delta'
python3 "${WORK}/held_scan.py" "${SCAN}" > "${WORK}/rescanned.txt"
if ! cmp -s "${WORK}/scanned.txt" "${WORK}/rescanned.txt"; then
  fail "the scan's fixture did not come back to what it was after the cases that stop it"
fi
}

part_queue_cold() { # sections 15-16: merge groups and patch_cold
# 15. merge_group: the queued group is classified by merge_group.base_sha..head_sha like a pull request (never a
#     full-matrix fallback when the base is there), several PRs in one group add up, and a missing or unreachable
#     base fails closed
HEAD="$(commit_paths docs/queued.md)"
assert_case "merge-group-docs-only" merge_group "${BASE_SHA}" "" "${HEAD}" false false false false
HEAD="$(commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "merge-group-ui" merge_group "${BASE_SHA}" "" "${HEAD}" false false true true
HEAD="$(commit_paths updater/pion/src/update_command.pion)"
SECOND_PR="$(PARENT="${HEAD}" commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "merge-group-two-prs-add-up" merge_group "${BASE_SHA}" "" "${SECOND_PR}" true true true true false false true
assert_case "merge-group-empty-base" merge_group "" "" "${HEAD}" true true true true true true true true true
assert_case "merge-group-unreachable-base" merge_group "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "" "${HEAD}" true true true true true true true true true
# a merge_group run takes neither the pull request's base nor the push's before SHA
HEAD="$(commit_paths docs/queued.md)"
OUT_FILE="${WORK}/out.${PART}.txt"
: > "${OUT_FILE}"
EVENT_NAME=merge_group PR_BASE_SHA="${BASE_SHA}" PUSH_BEFORE_SHA="${BASE_SHA}" MERGE_GROUP_BASE_SHA="" HEAD_SHA="${HEAD}" \
  REPO_DIR="${REPO}" GITHUB_OUTPUT="${OUT_FILE}" bash "${SCRIPT}" 2>/dev/null
grep -qx 'ui_mac=true' "${OUT_FILE}" && grep -qx 'ui_offline=true' "${OUT_FILE}" && grep -qx 'ui_win=true' "${OUT_FILE}" || fail "merge_group read a base other than MERGE_GROUP_BASE_SHA: $(cat "${OUT_FILE}")"
PASS_COUNT=$((PASS_COUNT + 1))

# 16. patch_cold: what patch-manifest.mjs cold-check reads switches it on; the rest of the repository does not, and
#     every fallback keeps it on
assert_cold() { # <name> <event> <base> <head> <want>
  local out_file="${WORK}/out.${PART}.txt" push_before=""
  local base="$3"
  if [[ "$2" == "push" ]]; then
    push_before="$3"
    base=""
  fi
  run_classifier "$2" "${base}" "${push_before}" "$4" "${out_file}"
  local output
  output="$(<"$out_file")"
  [[ $'\n'"$output"$'\n' == *$'\n'"patch_cold=$5"$'\n'* ]] || fail "$1: want patch_cold=$5, got:
$output"
  PASS_COUNT=$((PASS_COUNT + 1))
}
for ON in engine/scripts/verify-child-probe-binding.mjs engine/scripts/new-check.mjs \
  engine/scripts/patch-manifest.mjs engine/patches/manifest.json engine/patches/0001-zan.patch \
  engine/overlay/chrome/browser/ui/zan/zan_heartbeat.cc engine/overlay/chrome/browser/ui/zan/win_notes.md engine/overlay/chrome/app/theme/chromium/win/chromium.ico engine-manifest.json \
  unknown-root-config.toml .github/workflows/ci.yml .github/workflows/browser-desktops.yml .github/scripts/browser_desktops.py .github/actions/new-browser-action/action.yml; do
  HEAD="$(commit_paths "${ON}")"
  assert_cold "patch-cold-on-${ON}" pull_request "${BASE_SHA}" "${HEAD}" true
done
HEAD="$(commit_paths engine/patches/0004-sidebar-and-frame.patch)"
assert_cold "patch-cold-merge-group" merge_group "${BASE_SHA}" "${HEAD}" true
assert_cold "patch-cold-push" push "${BASE_SHA}" "${HEAD}" true
for OFF in docs/architecture.md ui/packages/zan_shell/src/sidebar.pion ui/packages/shell_ui/shell_style.pion \
  engine/VERSION updater/pion/src/update_command.pion ui/scripts/probe_test.py \
  ui/deps.env .github/scripts/integration-required.py; do
  HEAD="$(commit_paths "${OFF}")"
  assert_cold "patch-cold-off-${OFF}" pull_request "${BASE_SHA}" "${HEAD}" false
done
HEAD="$(commit_paths docs/only.md)"
assert_cold "patch-cold-push-no-before" push "" "${HEAD}" true
assert_cold "patch-cold-schedule" schedule "" "${HEAD}" true
assert_cold "patch-cold-other-event" workflow_dispatch "" "${HEAD}" true
assert_cold "patch-cold-merge-group-no-base" merge_group "" "${HEAD}" true

# the arm held to the repository as it is: the patch applier, every module it loads and file it reads from the Zan
# tree, and the manifest and its patches, each changed alone, switch patch_cold on
python3 - "${ROOT}" > "${WORK}/cold-held.txt" <<'PY'
import json, os, re, sys
root = sys.argv[1]
applier = "engine/scripts/patch-manifest.mjs"
text = open(os.path.join(root, applier), encoding="utf-8").read()
manifest = json.load(open(os.path.join(root, "engine/patches/manifest.json"), encoding="utf-8"))
held = {applier, "engine-manifest.json", "engine/patches/manifest.json", *manifest["apply"]["patches"]}
for rel in re.findall(r'^import .* from "([^"]+)";$', text, re.M):
    if not rel.startswith("node:"):
        sys.exit(f"patch-manifest.mjs imports {rel}: hold the patch_cold arm to it")
held.update(re.findall(r'"(engine/scripts/[^"]+\.mjs)"', text))
if "engine/scripts/verify-child-probe-binding.mjs" not in held:
    sys.exit("the scan of what patch-manifest.mjs reads no longer finds the child probe check")
for p in sorted(held):
    if not os.path.isfile(os.path.join(root, p)):
        sys.exit(f"{p} (read by the cold patch) does not exist")
    print(p)
PY
while IFS= read -r HELD_PATH; do
  HEAD="$(commit_paths "${HELD_PATH}")"
  assert_cold "patch-cold-held-${HELD_PATH}" pull_request "${BASE_SHA}" "${HEAD}" true
done < "${WORK}/cold-held.txt"
}

part_workflows() { # section 17 and pr-redlines.yml
# 17. The workflows wired for the merge queue and Integration Required: merge_group on the three required workflows,
#     the merge_group SHAs reaching the classifier, the cold input job, and Integration Required needing every other
#     job of ci.yml under the very if: the judge assumes
python3 - "${ROOT}" "${JUDGE}" <<'PY'
import json, re, subprocess, sys
root, judge = sys.argv[1], sys.argv[2]
def read(rel):
    return open(f"{root}/{rel}", encoding="utf-8").read()
for wf in ("ci.yml", "pr-redlines.yml", "ci-policy.yml"):
    text = read(f".github/workflows/{wf}")
    m_on = re.search(r"(?ms)^on:\n(?P<body>.*?)(?=^\S)", text)
    if not m_on or not re.search(r"(?m)^  merge_group:\n    types: \[checks_requested\]\n", m_on.group("body")):
        sys.exit(f"{wf} must run on merge_group: types: [checks_requested]")
    if not re.search(r"(?m)^  pull_request:", m_on.group("body")) or not re.search(r"(?m)^  push:\n    branches: \[main\]", m_on.group("body")):
        sys.exit(f"{wf} must keep pull_request and push to main")

text = read(".github/workflows/ci.yml")
redlines = read(".github/workflows/pr-redlines.yml")
saves = [step for step in redlines.split("\n      - ") if "actions/cache/save@" in step]
if (len(saves) != 1 or "actions/cache@" in redlines or "actions: write" in redlines
        or "        if: github.event_name == 'push' && github.ref == 'refs/heads/main' && steps.syntax.outputs.cache-hit != 'true'\n" not in saves[0]
        or "key: ${{ steps.syntax.outputs.cache-primary-key }}" not in saves[0]):
    sys.exit("only a main push may save the red-line syntax cache")
slot = 'zan-pr-redlines-v1-${RUNNER_ARCH}-${CLANG_ID}-'
if (slot.replace('CLANG_ID', 'clang_id') not in redlines
        or not any(' 2 ' in line and f'"{slot}"' in line for line in text.splitlines() if 'ci-prune-caches.sh' in line)):
    sys.exit("Linux cache pruning must retain two red-line snapshots per toolchain")

jobs = {}
for m in re.finditer(r"(?m)^  ([a-zA-Z0-9_-]+):\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text.split("\njobs:\n", 1)[1]):
    jobs[m.group(1)] = m.group("body")
for need in ("changes", "patch-cold-check", "integration-required"):
    if need not in jobs:
        sys.exit(f"ci.yml missing job {need}")
changes = jobs["changes"]
if "  workflow_dispatch:\n" not in text or "  schedule:\n    - cron: '17 */4 * * *'\n    - cron: '47 */4 * * *'\n" not in text:
    sys.exit("ci.yml must support manual runs, four-hour main cache warming, and four-hour full browser/leak patrol")
if "      actions: read\n" not in changes or "GH_TOKEN:" not in changes:
    sys.exit("changes needs Actions read access to verify a main push")
import runpy
reuse = runpy.run_path(f"{root}/.github/scripts/main-ci-reuse.py")
writers = {re.search(r"(?m)^    name: (.+)$", body)[1] for j, body in jobs.items()
           # changes saves what the merge queue's UI jobs wrote (held above); it refreshes no group itself.
           if j not in ("changes", "seed-browser-pip-win") and "actions/cache/save@" in body}
if reuse["GROUP_PATHS"].keys() != reuse["GROUP_WRITERS"].keys():
    sys.exit("each cache group needs both writers and scheduled refresh inputs")
if writers != set().union(*reuse["GROUP_WRITERS"].values()) or not text.startswith("name: " + reuse["WORKFLOW"] + "\n"):
    sys.exit("main-ci-reuse.py must track the workflow and all its cache-writing job names")
reach_hash_calls = re.findall(r"REACH_HASH: \$\{\{ hashFiles\(([^)]+)\) \}\}", changes)
if len(reach_hash_calls) != 1:
    sys.exit("ci.yml changes job must define REACH_HASH via hashFiles")
if len(re.findall(r"zan-(?:macos|win)-reach-v1-[^\n]*\$\{\{ needs\.changes\.outputs\.reach_hash \}\}", text)) < 4:
    sys.exit("ci.yml must use needs.changes.outputs.reach_hash for macOS/Windows reach cache keys and restore-keys")
reach_inputs = {p for call in reach_hash_calls for p in re.findall(r"'([^']+)'", call)}
for ui_group in ("ui_mac", "ui_win"):
    ui_push_inputs = set(reuse["INPUTS"]) | set(reuse["GROUP_PUSH_INPUTS"].get(ui_group, ()))
    if not reach_inputs <= ui_push_inputs:
        sys.exit(f"main-ci-reuse.py {ui_group} push inputs missing reach cache key inputs: {sorted(reach_inputs - ui_push_inputs)}")
if set(reuse["GROUP_COOLDOWNS"]) != {"ui_offline", "ui_win", "ui_mac"}:
    sys.exit(f"main-ci-reuse.py unexpected GROUP_COOLDOWNS keys: {sorted(reuse['GROUP_COOLDOWNS'])}")
for source in (text, read(".github/actions/setup-win-pion/action.yml")):
    for guard in re.findall(r"(?m)^ +if: (.+)\n +uses: actions/cache/save@", source):
        if not guard.startswith("github.ref == 'refs/heads/main' && steps."):
            sys.exit(f"main cache saves must include scheduled and manual main runs: {guard}")
for line in ("      updater_mac: ${{ steps.filter.outputs.updater_mac }}\n",
             "      ui_mac: ${{ steps.filter.outputs.ui_mac }}\n",
             "      ui_offline: ${{ steps.filter.outputs.ui_offline }}\n",
             "      ui_win: ${{ steps.filter.outputs.ui_win }}\n",
             "      ui_win_pr: ${{ steps.filter.outputs.ui_win_pr }}\n",
             "      only_job: ${{ steps.only_job.outputs.only_job }}\n",
             "      patch_cold: ${{ steps.filter.outputs.patch_cold }}\n",
             "          SCHEDULE_CRON: ${{ github.event.schedule }}\n",
             "          MERGE_GROUP_BASE_SHA: ${{ github.event.merge_group.base_sha }}\n",
             "          HEAD_SHA: ${{ github.event.merge_group.head_sha || github.sha }}\n"):
    if line not in changes:
        sys.exit(f"ci.yml changes job must carry {line.strip()!r}")
cold = jobs["patch-cold-check"]
for line in ("    if: needs.changes.outputs.patch_cold == 'true' && (github.event_name != 'workflow_dispatch' || needs.changes.outputs.only_job == '' || needs.changes.outputs.only_job == 'patch-cold-check')\n",
             "        run: node engine/scripts/patch-manifest.mjs cold-check\n"):
    if line not in cold:
        sys.exit(f"ci.yml patch-cold-check must carry {line.strip()!r}")
if "continue-on-error" in cold:
    sys.exit("ci.yml patch-cold-check must stop on a failure")

prune_job = jobs.get("prune-caches", "")
if (not prune_job
        or "    runs-on: ubuntu-latest\n" not in prune_job
        or "    if: always() && github.ref == 'refs/heads/main' && (github.event_name == 'push' || github.event_name == 'schedule' || github.event_name == 'workflow_dispatch')" not in prune_job
        or "sh .github/scripts/ci-prune-caches.sh" not in prune_job):
    sys.exit("ci.yml prune-caches must run on ubuntu-latest for refs/heads/main non-PR/non-MQ events only")
for desktop_job in ("updater-win", "win-installer-smoke", "native-ui", "native-ui-win"):
    if "actions: write" in jobs[desktop_job] or "sh .github/scripts/ci-prune-caches.sh" in jobs[desktop_job]:
        sys.exit(f"ci.yml {desktop_job} must delegate cache pruning to prune-caches")
if "zan-upstream-" not in jobs["patch-cold-check"] or "actions: write" in jobs["patch-cold-check"]:
    sys.exit("ci.yml patch-cold-check must delegate zan-upstream- pruning without actions: write")
ir = jobs["integration-required"]
if "    name: Integration Required\n" not in ir or "    if: always()\n" not in ir:
    sys.exit("ci.yml integration-required must be named Integration Required and run if: always()")
if "continue-on-error" in ir or "python3 -I -B .github/scripts/integration-required.py" not in ir:
    sys.exit("ci.yml integration-required must run integration-required.py and stop on its failure")
for line in ("          NEEDS_JSON: ${{ toJSON(needs) }}\n", "          EVENT_NAME: ${{ github.event_name }}\n",
             "          PR_DRAFT: ${{ github.event.pull_request.draft }}\n",
             "          SCHEDULE_CRON: ${{ github.event.schedule }}\n"):
    if line not in ir:
        sys.exit(f"ci.yml integration-required must pass {line.strip()!r}")
m_needs = re.search(r"(?m)^    needs: \[([^\]]*)\]$", ir)
needs = {n.strip() for n in m_needs.group(1).split(",")} if m_needs else set()
others = set(jobs) - {"integration-required", "prune-caches", "seed-browser-pip-win"}
if needs != others:
    sys.exit(f"ci.yml integration-required needs {sorted(needs)} but the other jobs are {sorted(others)}")
spec = json.loads(subprocess.check_output([sys.executable, judge, "--spec"], text=True))
if set(spec) != others - {"changes"}:
    sys.exit(f"integration-required.py judges {sorted(spec)} but ci.yml runs {sorted(others - {'changes'})}")
for job, expr in spec.items():
    m_if = re.search(r"(?m)^    if: (.+)$", jobs[job])
    if not m_if or m_if.group(1).strip() != expr:
        sys.exit(f"ci.yml {job} if: {m_if and m_if.group(1)!r} differs from what integration-required.py assumes: {expr!r}")
    needs_line = {"browser-mac": "[changes, native-ui]", "browser-win": "[changes, native-ui-win]"}.get(job, "changes")
    if f"    needs: {needs_line}\n" not in jobs[job]:
        sys.exit(f"ci.yml {job} must need {needs_line}")
outputs = set(re.findall(r"(?m)^      ([a-z_]+): \$\{\{ steps\.filter\.outputs\.\1 \}\}$", changes))
judged = set(json.loads(subprocess.check_output([sys.executable, "-c",
    "import importlib.util,json,sys;s=importlib.util.spec_from_file_location('j',sys.argv[1]);m=importlib.util.module_from_spec(s);"
    "s.loader.exec_module(m);print(json.dumps(m.OUTPUTS))", judge], text=True)))
if outputs != judged:
    sys.exit(f"changes outputs {sorted(outputs)} differ from the outputs integration-required.py checks {sorted(judged)}")
seed_out = "      seed_browser_pip_win: ${{ steps.browser_pip_seed.outputs.seed_browser_pip_win }}\n"
if seed_out not in changes:
    sys.exit("ci.yml changes job must output seed_browser_pip_win")
seed_job = jobs.get("seed-browser-pip-win", "")
if (not seed_job
        or "    runs-on: windows-2022\n" not in seed_job
        or "    timeout-minutes: 3\n" not in seed_job
        or "    if: github.event_name == 'push' && github.ref == 'refs/heads/main' && needs.changes.outputs.seed_browser_pip_win == 'true'\n" not in seed_job
        or "python .github/scripts/browser_desktops.py seed-site \"$site_dir\"" not in seed_job
        or "key: zan-browser-site-v1-${{ runner.os }}-${{ runner.arch }}-py312-${{ hashFiles('ui/scripts/real_browser/requirements.txt') }}" not in seed_job):
    sys.exit("ci.yml seed-browser-pip-win must be push-main cache-miss gated on windows-2022 with exact browser-desktops key")
PY
PASS_COUNT=$((PASS_COUNT + 1))

# Verify the Windows browser pip site-packages cache check step in ci.yml (non-push/main, hit, miss, fail-open).
python3 - "${CI_YML}" > "${WORK}/pip-seed-check.sh" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
m = re.search(r"(?m)^      - name: Check Windows browser pip site-packages cache\n(?:        (?!run:).*\n)*        run: \|\n(?P<body>(?:          .*\n|\n)+)", text)
if not m:
    sys.exit("ci.yml: Check Windows browser pip site-packages cache step run block not found")
print("".join(line[10:] if line.strip() else "\n" for line in m.group("body").splitlines(True)), end="")
PY
pip_seed_case() {
  local label="$1" ev="$2" ref="$3" tok="$4" mode="$5" want="$6" out="${WORK}/pip-seed.out" got
  : > "${out}"
  gh() {
    case "${mode}" in
      zero) echo 0 ;;
      one) echo 1 ;;
      fail) return 1 ;;
      bad) echo nope ;;
      never) echo "unexpected gh call" >&2; return 99 ;;
    esac
  }
  export -f gh
  EVENT_NAME="${ev}" REF_NAME="${ref}" GH_TOKEN="${tok}" REQ_HASH="abc123" \
    GITHUB_REPOSITORY="AFK-surf/zan" GITHUB_OUTPUT="${out}" mode="${mode}" \
    bash "${WORK}/pip-seed-check.sh" >/dev/null 2>&1 || fail "pip seed check (${label}) exited non-zero"
  got="$(cat "${out}")"
  [[ "${got}" == "seed_browser_pip_win=${want}" ]] || fail "pip seed check (${label}): got '${got}', want 'seed_browser_pip_win=${want}'"
}
pip_seed_case "pr-skip" pull_request refs/pull/1/merge tok never false
pip_seed_case "mg-skip" merge_group refs/heads/gh-readonly-queue/main/pr-1 tok never false
pip_seed_case "branch-skip" push refs/heads/feat tok never false
pip_seed_case "empty-token" push refs/heads/main "" never false
pip_seed_case "cache-hit" push refs/heads/main tok one false
pip_seed_case "cache-miss" push refs/heads/main tok zero true
pip_seed_case "api-fail-open" push refs/heads/main tok fail false
pip_seed_case "api-bad-open" push refs/heads/main tok bad false
unset -f gh
PASS_COUNT=$((PASS_COUNT + 1))

# ci.yml workflow_dispatch only_job input resolution: empty/'all' -> '', valid job id -> itself, invalid -> error,
# non-workflow_dispatch events -> always '' regardless of INPUT_ONLY_JOB
python3 - "${CI_YML}" > "${WORK}/soak-run.sh" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
m = re.search(r"(?m)^      - name: Resolve workflow_dispatch only_job input\n(?:        (?!run:).*\n)*        run: \|\n(?P<body>(?:          .*\n|\n)+)", text)
if not m:
    sys.exit("ci.yml: Resolve workflow_dispatch only_job input step run block not found")
print("".join(line[10:] if line.strip() else "\n" for line in m.group("body").splitlines(True)), end="")
PY
soak_case() { # <label> <want_rc> <event> <input_only_job> <want_only_job>
  local label="$1" want_rc="$2" ev="$3" inp="$4" want_val="$5" out="${WORK}/soak.out" rc=0
  : > "${out}"
  EVENT_NAME="${ev}" INPUT_REPEATS=1 INPUT_SUITES=all INPUT_ONLY_JOB="${inp}" GITHUB_OUTPUT="${out}" \
    bash "${WORK}/soak-run.sh" 2>/dev/null || rc=$?
  if [[ "$(( rc != 0 ))" -ne "${want_rc}" ]]; then
    fail "soak only_job (${label}): exit ${rc}, want ${want_rc}"
  fi
  if [[ "${want_rc}" -eq 0 ]]; then
    local got_val
    got_val="$(awk -F= '$1=="only_job"{print $2}' "${out}")"
    if [[ "${got_val}" != "${want_val}" ]]; then
      fail "soak only_job (${label}): got '${got_val}', want '${want_val}'"
    fi
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
soak_case "dispatch-empty" 0 workflow_dispatch "" ""
soak_case "dispatch-all" 0 workflow_dispatch "all" ""
for VALID_JOB in updater updater-win updater-win-sfx win-installer-smoke native-ui native-ui-offline native-ui-win browser-mac browser-win patch-cold-check; do
  soak_case "dispatch-${VALID_JOB}" 0 workflow_dispatch "${VALID_JOB}" "${VALID_JOB}"
done
soak_case "dispatch-invalid" 1 workflow_dispatch "bogus-job" ""
# Invalid multiline only_job input must fail without echoing raw user input into workflow annotations
SOAK_ERR=""
SOAK_RC=0
SOAK_ERR="$(EVENT_NAME=workflow_dispatch INPUT_ONLY_JOB=$'bad\n::warning::injected' GITHUB_OUTPUT="${WORK}/soak.out" \
  bash "${WORK}/soak-run.sh" 2>&1)" || SOAK_RC=$?
if [[ "${SOAK_RC}" -eq 0 || "${SOAK_ERR}" == *"injected"* || "${SOAK_ERR}" != *"::error::Invalid only_job input"* ]]; then
  fail "soak only_job multiline error echoed raw input or did not fail: rc=${SOAK_RC} err=${SOAK_ERR}"
fi
PASS_COUNT=$((PASS_COUNT + 1))
for NON_DISPATCH in pull_request merge_group push schedule; do
  soak_case "${NON_DISPATCH}-ignores-only-job" 0 "${NON_DISPATCH}" "native-ui-win" ""
done

# pr-redlines.yml's base selection, run as it is written against a stub check-pr-budget.sh: the merge group's own
# base (with --merge-group), never HEAD~1, and a stop when the base is missing, HEAD is not the group's head, or the
# event is one it does not know. The block runs this very file: the repositories it runs in here carry a stub of it.
python3 - "${ROOT}/.github/workflows/pr-redlines.yml" > "${WORK}/redlines-run.sh" <<'PY'
import os, re, sys
text = open(sys.argv[1], encoding="utf-8").read()
m = re.search(r"(?m)^      - name: Enforce [^\n]*\n(?:        (?!run:).*\n)*        run: \|\n(?P<body>(?:          .*\n|\n)+)", text)
if not m:
    sys.exit("pr-redlines.yml: red-line step run block not found")
print("".join(line[10:] if line.strip() else "\n" for line in m.group("body").splitlines(True)), end="")
PY
RL="${WORK}/redlines"
rm -rf "${RL}"
mkdir -p "${RL}/ui/scripts" "${RL}/.github/scripts"
printf '#!/usr/bin/env bash\n' > "${RL}/.github/scripts/test-classify-ci-changes.sh"
git -C "${RL}" init -q
printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$*"\n' > "${RL}/ui/scripts/check-pr-budget.sh"
git -C "${RL}" add -A
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q -m base
RL_BASE="$(git -C "${RL}" rev-parse HEAD)"
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q --allow-empty -m group
RL_HEAD="$(git -C "${RL}" rev-parse HEAD)"
redlines() { # <want exit: 0, or 1 for any failure> <want args> <env...>
  local want_rc="$1" want_args="$2" got rc=0
  shift 2
  got="$(cd "${RL}" && env -i PATH="${PATH}" HOME="${HOME}" "$@" bash -e "${WORK}/redlines-run.sh" 2>/dev/null)" || rc=$?
  if [[ "$(( rc != 0 ))" -ne "${want_rc}" ]] || { [[ "${want_rc}" -eq 0 ]] && [[ "${got}" != "${want_args}" ]]; }; then
    fail "pr-redlines.yml base for $*: exit ${rc} args '${got}', want exit ${want_rc} args '${want_args}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
redlines 0 "--require-base --merge-group ${RL_BASE}" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${RL_BASE}" \
  MERGE_GROUP_HEAD_SHA="${RL_HEAD}" PR_BASE_SHA= PUSH_BEFORE_SHA="${RL_HEAD}"
redlines 1 "" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA= MERGE_GROUP_HEAD_SHA="${RL_HEAD}" PUSH_BEFORE_SHA="${RL_BASE}"
redlines 1 "" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${RL_BASE}" MERGE_GROUP_HEAD_SHA="${RL_BASE}"
redlines 0 "--require-base ${RL_BASE}" EVENT_NAME=pull_request PR_BASE_SHA="${RL_BASE}" PUSH_BEFORE_SHA=
redlines 0 "--require-base ${RL_BASE}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_BASE}"
redlines 0 "--require-base HEAD~1" EVENT_NAME=push PUSH_BEFORE_SHA=0000000000000000000000000000000000000000
redlines 1 "" EVENT_NAME=workflow_dispatch PR_BASE_SHA="${RL_BASE}"
# a push that lands two commits (the queue merged a batch) is held like the merge group it came from; one commit is not
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q --allow-empty -m "second pr of the batch"
redlines 0 "--require-base --merge-group ${RL_BASE}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_BASE}"
redlines 0 "--require-base ${RL_HEAD}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_HEAD}"
redlines 1 "" EVENT_NAME=push PUSH_BEFORE_SHA=deadbeefdeadbeefdeadbeefdeadbeefdeadbeef

# the same against the real check-pr-budget.sh on a copy of this repository: a batch of two +700-line PRs pushed to
# main passes (the per-PR cap is reported), one +1,400-line commit still fails it, and a .tsx in the batch fails
#     (each batch on a clone of its own, the three side by side)
rb_case() { # <name> <want exit> <what its log must hold, or ""> <what it says when it does not> <file:lines:message>...
  local name="$1" want="$2" text="$3" missing="$4" rb="${WORK}/redlines-batch-$1" base rc=0 spec file lines message
  shift 4
  git clone -q --shared --no-checkout "${ROOT}" "${rb}"
  git -C "${rb}" checkout -q --detach "$(git -C "${ROOT}" rev-parse HEAD)"
  cp "${RL}/.github/scripts/test-classify-ci-changes.sh" "${rb}/.github/scripts/test-classify-ci-changes.sh"
  git -C "${rb}" -c user.name="Test" -c user.email=test@example.com commit -q -a -m "stub this file"
  base="$(git -C "${rb}" rev-parse HEAD)"
  for spec in "$@"; do
    IFS=: read -r file lines message <<< "${spec}"
    mkdir -p "${rb}/$(dirname -- "${file}")"
    seq 1 "${lines}" | sed 's/^/batch line /' >> "${rb}/${file}"
    git -C "${rb}" add -- "${file}"
    git -C "${rb}" -c user.name="Test" -c user.email=test@example.com commit -q -m "${message}"
  done
  (cd "${rb}" && env -i PATH="${PATH}" HOME="${HOME}" CXX="${STUB_CXX}" EVENT_NAME=push PUSH_BEFORE_SHA="${base}" \
    bash -e "${WORK}/redlines-run.sh") > "${rb}.log" 2>&1 || rc=$?
  if [[ "${rc}" -ne "${want}" ]]; then
    fail "pr-redlines.yml with check-pr-budget.sh (${name}): exit ${rc}, want ${want}
$(tail -5 "${rb}.log")"
  fi
  if [[ -n "${text}" ]] && ! grep -q -- "${text}" "${rb}.log"; then
    fail "${missing}"
  fi
}
RB_RUNS=()
rb_case "two +700-line PRs pushed together" 0 '^NOTE: merge group diff (+1400 lines)' "the batch push did not report the cap" \
  "docs/batch-a.txt:700:first pr" "docs/batch-b.txt:700:second pr" &
RB_RUNS+=("$!")
rb_case "one +1,400-line commit" 1 "" "" "docs/batch-c.txt:1400:one large pr" &
RB_RUNS+=("$!")
rb_case "a .tsx in the batch" 1 'zero-React red line violated' "the batch .tsx was not refused as a red line" \
  "docs/batch-a.txt:700:first pr" "ui/sample.tsx:3:second pr" &
RB_RUNS+=("$!")
# every batch waited for before any failure is told (none left writing to WORK when it goes)
RB_FAILED=0
for RB_RUN in "${RB_RUNS[@]}"; do
  if wait "${RB_RUN}"; then
    PASS_COUNT=$((PASS_COUNT + 1))
  else
    RB_FAILED=$((RB_FAILED + 1))
  fi
done
if [[ "${RB_FAILED}" -gt 0 ]]; then
  fail "${RB_FAILED} batch(es) of pr-redlines.yml with check-pr-budget.sh failed (above)"
fi
}

part_judge() { # section 18: integration-required.py
# 18. integration-required.py judged on toJSON(needs) as Actions hands it over: a due job must succeed, a job not due
#     must be skipped, and a failed or malformed classification, a cancellation, a due job skipped, a job that ran
#     although not due, or a needs set out of step with the table each fail it
python3 -I -B - "${JUDGE}" <<'PY'
import contextlib, io, json, os, runpy, subprocess, sys
judge = sys.argv[1]
JOBS = ("updater", "updater-win", "updater-win-sfx", "win-installer-smoke", "native-ui", "native-ui-offline", "native-ui-win", "browser-mac", "browser-win", "patch-cold-check")
FALSE = dict(updater="false", updater_win="false", updater_win_sfx="false", updater_win_sfx_pr="false", updater_mac="false", installer="false", ui_mac="false", ui_mac_pr="false", ui_offline="false", ui_win="false", ui_win_pr="false", browser="false", leak_long="false",
             patch_cold="false")
DUE = {"updater": "updater", "updater-win": "updater_win", "updater-win-sfx": "updater_win_sfx", "win-installer-smoke": "installer", "native-ui": "ui_mac",
       "native-ui-offline": "ui_offline", "native-ui-win": "ui_win", "browser-mac": "browser", "browser-win": "browser", "patch-cold-check": "patch_cold"}

def needs(outputs=None, changes="success", only_job="", **results):
    outputs = {**FALSE, **(outputs or {})}
    if only_job:
        outputs["only_job"] = only_job
    n = {"changes": {"result": changes, "outputs": outputs if changes == "success" else {}}}
    for job in JOBS:
        due = changes == "success" and outputs.get(DUE[job]) == "true"
        n[job] = {"result": results.get(job.replace("-", "_"), "success" if due else "skipped"), "outputs": {}}
    return n

# Exercise the actual JSON, environment, report and exit paths on every permutation.
# Keep process isolation checks at the CLI boundaries, comparing both streams exactly.
main = runpy.run_path(judge)["main"]
os.environ.pop("GITHUB_STEP_SUMMARY", None)

def run(n, event="merge_group", draft="", schedule_cron="", raw=None, cli=False):
    os.environ.update(
        NEEDS_JSON=raw if raw is not None else json.dumps(n),
        EVENT_NAME=event,
        PR_DRAFT=draft,
        SCHEDULE_CRON=schedule_cron,
    )
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = main([judge])
    if cli:
        p = subprocess.run([sys.executable, "-I", "-B", judge], capture_output=True, text=True)
        if (p.returncode, p.stdout, p.stderr) != (rc, out.getvalue(), err.getvalue()):
            sys.exit(f"CLI differs from main for {event}: {p!r}")
    return rc, out.getvalue()

ALL = {k: "true" for k in FALSE}
cases = [
    ("everything due and green", needs(ALL), {}, 0),
    ("docs only: every job skipped as planned", needs(), {}, 0),
    ("ui and browser: both platforms and their browser gates pass", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}), {}, 0),
    ("merge group: everything due and green", needs(ALL), {"event": "merge_group", "draft": ""}, 0),
    ("push: everything due and green", needs(ALL), {"event": "push", "draft": ""}, 0),
    ("Mac desktop skipped", needs(ALL, browser_mac="skipped"), {}, 1),
    ("Windows desktop failed", needs(ALL, browser_win="failure"), {}, 1),
    ("classification failed", needs(changes="failure"), {}, 1),
    ("classification cancelled", needs(changes="cancelled"), {}, 1),
    ("classification skipped", needs(changes="skipped"), {}, 1),
    ("classification cancelled after writing its outputs", {**needs(), "changes": {"result": "cancelled", "outputs": FALSE}}, {}, 1),
    ("classification output missing", {**needs(), "changes": {"result": "success", "outputs": {k: v for k, v in FALSE.items() if k != "patch_cold"}}}, {}, 1),
    ("classification output malformed", needs({"ui_mac": ""}), {}, 1),
    ("due job failed", needs(ALL, updater="failure"), {}, 1),
    ("due job cancelled", needs(ALL, native_ui_win="cancelled"), {}, 1),
    ("due job skipped", needs({"patch_cold": "true"}, patch_cold_check="skipped"), {}, 1),
    ("merge group: native-ui skipped although due", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}, native_ui="skipped"), {"event": "merge_group", "draft": ""}, 1),
    ("merge group: native-ui-offline failed", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}, native_ui_offline="failure"), {"event": "merge_group", "draft": ""}, 1),
    ("merge group: ui on all halves of the native UI gate", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}), {"event": "merge_group", "draft": ""}, 0),
    ("push: independent ui_offline + ui_win refresh while ui_mac skipped", needs({"ui_offline": "true", "ui_win": "true"}), {"event": "push", "draft": ""}, 0),
    ("job not due ran anyway", needs(win_installer_smoke="success"), {}, 1),
    ("job not due failed", needs(updater_win="failure"), {}, 1),
    ("ZANSFX02 acceptance failed", needs({"updater_win": "true", "updater_win_sfx": "true"}, updater_win_sfx="failure"), {}, 1),
    ("ZANSFX02 acceptance cancelled", needs({"updater_win": "true", "updater_win_sfx": "true"}, updater_win_sfx="cancelled"), {}, 1),
    ("ZANSFX02 acceptance skipped although due", needs({"updater_win": "true", "updater_win_sfx": "true"}, updater_win_sfx="skipped"), {}, 1),
    ("ZANSFX02 acceptance ran although not due", needs(updater_win_sfx="success"), {}, 1),
    ("updater_win only: both Windows installer jobs green", needs({"updater_win": "true", "updater_win_sfx": "true"}), {}, 0),
    ("two jobs green, their combination red", needs(ALL, native_ui="failure", native_ui_win="failure"), {}, 1),
    ("needs missing a job", {k: v for k, v in needs(ALL).items() if k != "patch-cold-check"}, {}, 1),
    ("needs with a job the table does not know", {**needs(ALL), "new-job": {"result": "success", "outputs": {}}}, {}, 1),
]
PR_JOBS = {"updater", "updater-win", "native-ui-offline", "patch-cold-check"}
PR_JOBS_ALL_NARROW = PR_JOBS | {"native-ui-win", "native-ui", "updater-win-sfx"}
WARM = {"native-ui", "native-ui-offline", "native-ui-win", "updater-win", "win-installer-smoke", "patch-cold-check"}
for label, event, draft, schedule_cron, outputs, only_job, due in (
    ("ready PR (all + win/mac/sfx narrow)", "pull_request", "false", "", ALL, "", PR_JOBS_ALL_NARROW),
    ("draft PR (all + win/mac/sfx narrow)", "pull_request", "true", "", ALL, "", PR_JOBS_ALL_NARROW),
    ("ready PR (non-narrow)", "pull_request", "false", "", {**ALL, "ui_win_pr": "false", "ui_mac_pr": "false", "updater_win_sfx_pr": "false"}, "", PR_JOBS),
    ("UI-only non-Win PR", "pull_request", "false", "", {"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}, "", {"native-ui-offline"}),
    ("UI-only Win PR", "pull_request", "false", "", {"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "ui_win_pr": "true", "browser": "true"}, "", {"native-ui-offline", "native-ui-win"}),
    ("UI-only Mac PR", "pull_request", "false", "", {"ui_mac": "true", "ui_mac_pr": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}, "", {"native-ui-offline", "native-ui"}),
    ("Updater SFX PR", "pull_request", "false", "", {"updater": "true", "updater_win": "true", "updater_win_sfx": "true", "updater_win_sfx_pr": "true", "installer": "true"}, "", {"updater", "updater-win", "updater-win-sfx"}),
    ("queued group", "merge_group", "", "", ALL, "", set(JOBS)),
    ("push without proof", "push", "", "", ALL, "", set(JOBS)),
    ("verified push with cold caches", "push", "", "", {**ALL, "browser": "false", "leak_long": "false", "updater_win_sfx": "false", "updater_win_sfx_pr": "false", "ui_mac_pr": "false", "ui_win_pr": "false"}, "", set(JOBS) - {"browser-mac", "browser-win", "updater-win-sfx"}),
    ("verified warm push", "push", "", "", FALSE, "", set()),
    ("scheduled warm", "schedule", "", "", {DUE[j]: "true" for j in WARM}, "", WARM),
    ("scheduled warm explicit cron", "schedule", "", "17 */4 * * *", {DUE[j]: "true" for j in WARM}, "", WARM),
    ("scheduled full patrol", "schedule", "", "47 */4 * * *", {"ui_mac": "true", "ui_win": "true", "browser": "true", "leak_long": "true"}, "", {"native-ui", "native-ui-win", "browser-mac", "browser-win"}),
    ("scheduled UI only", "schedule", "", "", {"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}, "", {"native-ui", "native-ui-offline", "native-ui-win"}),
    ("scheduled Win+Offline UI only", "schedule", "", "", {"ui_offline": "true", "ui_win": "true"}, "", {"native-ui-offline", "native-ui-win"}),
    ("idle schedule", "schedule", "", "", FALSE, "", set()),
    ("manual full", "workflow_dispatch", "", "", ALL, "", set(JOBS)),
    ("manual only updater-win-sfx", "workflow_dispatch", "", "", ALL, "updater-win-sfx", {"updater-win-sfx"}),
    ("manual only native-ui-win", "workflow_dispatch", "", "", ALL, "native-ui-win", {"native-ui-win"}),
    ("manual only native-ui", "workflow_dispatch", "", "", ALL, "native-ui", {"native-ui"}),
    ("manual only native-ui-offline", "workflow_dispatch", "", "", ALL, "native-ui-offline", {"native-ui-offline"}),
    ("manual only updater-win", "workflow_dispatch", "", "", ALL, "updater-win", {"updater-win"}),
    ("manual only browser-win", "workflow_dispatch", "", "", ALL, "browser-win", {"native-ui-win", "browser-win"}),
    ("manual only browser-mac", "workflow_dispatch", "", "", ALL, "browser-mac", {"native-ui", "browser-mac"}),
):
    kw = dict(event=event, draft=draft, schedule_cron=schedule_cron)
    results = {j.replace("-", "_"): "success" if j in due else "skipped" for j in JOBS}
    cases.append((label, needs(outputs, only_job=only_job, **results), kw, 0))
    for job in JOBS:
        wrong = "skipped" if job in due else "success"
        cases.append((f"{label}: {job} {wrong}", needs(outputs, only_job=only_job, **{**results, job.replace("-", "_"): wrong}), kw, 1))
cases.extend([
    ("schedule with SFX", needs({"updater_win_sfx": "true"}, updater_win_sfx="skipped"), {"event": "schedule"}, 1),
    ("schedule with updater", needs({"updater": "true"}), {"event": "schedule"}, 1),
    ("schedule with browser", needs({"browser": "true"}, browser_mac="skipped", browser_win="skipped"), {"event": "schedule"}, 1),
    ("schedule cache cron with browser", needs({"browser": "true"}), {"event": "schedule", "schedule_cron": "17 */4 * * *"}, 1),
    ("schedule patrol cron missing leak_long", needs({"ui_mac": "true", "ui_win": "true", "browser": "true"}), {"event": "schedule", "schedule_cron": "47 */4 * * *"}, 1),
    ("schedule patrol cron extra updater", needs({"ui_mac": "true", "ui_win": "true", "browser": "true", "leak_long": "true", "updater": "true"}), {"event": "schedule", "schedule_cron": "47 */4 * * *"}, 1),
    ("schedule with leak gate", needs({"leak_long": "true"}), {"event": "schedule"}, 1),
    ("schedule with updater_mac", needs({"updater_mac": "true"}), {"event": "schedule"}, 1),
    ("schedule with ui_win_pr", needs({"ui_win_pr": "true"}), {"event": "schedule"}, 1),
    ("schedule with ui_mac_pr", needs({"ui_mac_pr": "true"}), {"event": "schedule"}, 1),
    ("schedule with updater_win_sfx_pr", needs({"updater_win_sfx_pr": "true"}), {"event": "schedule"}, 1),
    ("PR ui_win_pr without ui_win", needs({"ui_win_pr": "true"}), {"event": "pull_request"}, 1),
    ("merge_group ui_win_pr without ui_win", needs({"ui_win_pr": "true"}), {"event": "merge_group"}, 1),
    ("PR ui_mac_pr without ui_mac", needs({"ui_mac_pr": "true"}), {"event": "pull_request"}, 1),
    ("merge_group ui_mac_pr without ui_mac", needs({"ui_mac_pr": "true"}), {"event": "merge_group"}, 1),
    ("PR updater_win_sfx_pr without updater_win_sfx", needs({"updater_win_sfx_pr": "true"}), {"event": "pull_request"}, 1),
    ("merge_group updater_win_sfx_pr without updater_win_sfx", needs({"updater_win_sfx_pr": "true"}), {"event": "merge_group"}, 1),
    ("empty dispatch", needs(), {"event": "workflow_dispatch"}, 1),
    ("dispatch unknown only_job", needs(ALL, only_job="nonexistent"), {"event": "workflow_dispatch"}, 1),
    ("pull_request with only_job", needs(ALL, only_job="native-ui-win"), {"event": "pull_request"}, 1),
    ("merge_group with only_job", needs(ALL, only_job="native-ui-win"), {"event": "merge_group"}, 1),
    ("push with only_job", needs(ALL, only_job="native-ui-win"), {"event": "push"}, 1),
    ("unknown event", needs(), {"event": "unknown"}, 1),
])
cli_cases = {"everything due and green", "unknown event", "pull_request with only_job"}
for label, n, kw, want in cases:
    rc, out = run(n, **kw, cli=label in cli_cases)
    if rc != want:
        sys.exit(f"integration-required.py ({label}): exit {rc}, want {want}\n{out}")
for label, raw in (("NEEDS_JSON empty", ""), ("NEEDS_JSON not JSON", "{"), ("NEEDS_JSON a list", "[]")):
    rc, out = run(None, raw=raw, cli=True)
    if rc != 1:
        sys.exit(f"integration-required.py ({label}): exit {rc}, want 1\n{out}")
rc, out = run(needs(ALL, updater="failure", native_ui="cancelled"), cli=True)
if rc != 1:
    sys.exit(f"multi-failure report exited {rc}, want 1")
for want in ("FAIL  updater: due, result 'failure'", "FAIL  native-ui: due, result 'cancelled'", "ok    patch-cold-check: success"):
    if want not in out:
        sys.exit(f"integration-required.py report misses {want!r}:\n{out}")
print(len(cases) + 4)
PY
PASS_COUNT=$((PASS_COUNT + 1))
}

part_main() { # section 19: the main classifier against an Actions stub
# 19. Exercise the real main classifier with a local Actions API stub and actual Git history.
check_main() {
  local head="$1"
  local log="$WORK/main.${2//\//_}.log"
  python3 -I -B - "${SCRIPT}" "${REPO}" "${BASE_SHA}" "${head}" "$2" 2>"$log" <<'PYTEST' || { cat "$log" >&2; return 1; }
import contextlib, io, json, os, runpy, subprocess, sys, threading
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

script, repo, base, head, mode = sys.argv[1:]
class Actions(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def log_message(self, *args):
        pass

    def do_GET(self):
        self.server.clients.add(self.client_address)
        target = urlsplit(self.path)
        prefix = "/repos/fixture/fixture/actions/"
        params = parse_qs(target.query)
        if self.headers.get("Authorization") != "Bearer fixture" or not target.path.startswith(prefix):
            self.send_error(403)
            return
        path = target.path[len(prefix):]
        if path == "workflows/ci.yml/runs" and params.get("event") == ["merge_group"] and params.get("head_sha") == [head]:
            data = self.server.mq
        elif path == "workflows/ci.yml/runs" and params.get("branch") == ["main"] and "head_sha" not in params:
            data = self.server.main
        elif path in self.server.jobs:
            self.server.lookups.append(path)
            data = self.server.jobs[path]
        else:
            data = None
        if data is None:
            self.send_error(503)
            return
        body = json.dumps(data).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

server = ThreadingHTTPServer(("127.0.0.1", 0), Actions)
threading.Thread(target=server.serve_forever, args=(0.01,), daemon=True).start()

def run(event, age=1, **fields):
    created = datetime.now(timezone.utc) - timedelta(hours=age)
    return dict(name="CI (Native UI & Updater)", event=event, head_sha=head if event == "merge_group" else base,
                head_branch="main", status="completed", conclusion="success", id=1,
                created_at=created.strftime("%Y-%m-%dT%H:%M:%SZ")) | fields

group, warm = run("merge_group", head_branch="gh-readonly-queue/main/pr-1"), run("push")
mac = "Native GPU UI (Pion+Invar macOS Tests & AppKit Smoke)"
offline = "Native UI Offline Tests (C++20 Sanitizers & Python)"
win = "Native GPU UI (Pion+Invar Windows DLL & Win32 Embed Smoke)"
linux = "Pion Updater Tests"
writers = [mac, offline, win, linux, "Pion Updater Tests (Windows)", "Windows Single-File Pion+Invar SFX E2E Smoke",
           "Patch Manifest Cold Check"]
verified = {"updater", "updater_win", "installer", "ui_mac", "ui_offline", "ui_win", "patch_cold"}
full = verified | {"browser", "leak_long", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "ui_mac_pr", "ui_win_pr"}
scheduled = verified - {"updater"}

def jobs(names):
    return {"jobs": [dict(name=name, conclusion="success" if name in names else "skipped") for name in writers]}

# Each mode owns its interpreter and HTTP server. The Git fixture is shared. Exercise
# the shell/CLI boundary on both events, including bypass and fallback paths.
helper = os.path.join(os.path.dirname(script), "main-ci-reuse.py")
entry = runpy.run_path(helper)
os.chdir(repo)

def check(label, want, mq=group, recent=(warm,), succeeded=writers, ref="refs/heads/main",
          event="push", token="fixture", older=(), cli=False):
    server.mq = {"workflow_runs": [mq]} if mq else None
    server.main = {"workflow_runs": recent} if recent is not None else None
    server.jobs = {"runs/1/jobs": jobs(succeeded), "runs/3/jobs": jobs(older), "runs/2/jobs": jobs([])}
    server.jobs["runs/4/jobs"] = None
    server.lookups = []
    server.clients = set()
    env = dict(os.environ, GITHUB_API_URL=f"http://127.0.0.1:{server.server_port}", GH_TOKEN=token,
               GITHUB_REF=ref, GITHUB_REPOSITORY="fixture/fixture", GITHUB_SHA=head, HEAD_SHA=head,
               EVENT_NAME=event, PUSH_BEFORE_SHA=base, REPO_DIR=repo, GITHUB_OUTPUT="")
    if cli:
        output = subprocess.check_output(["bash", script], env=env, text=True, stderr=subprocess.PIPE)
        active = {k for k, v in (line.split("=") for line in output.splitlines()) if v == "true"}
    else:
        # These heads select every writer on push, and the four scheduled writers on schedule.
        # Keep the actual argument parser, HTTP transport, Git ancestry and path checks.
        groups = scheduled if event == "schedule" else verified
        sys.argv = [helper, *(["--schedule"] if event == "schedule" else []), head, *sorted(groups)]
        os.environ.update(env)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            entry["main"]()
        result = out.getvalue()
        skipped = set() if result == "run\n" else set(result.split())
        if not skipped <= full or result != (" ".join(sorted(skipped)) or "run") + "\n":
            sys.exit(f"{label}: malformed reuse output {result!r}")
        active = (scheduled if event == "schedule" else full) - skipped
    if active != want:
        sys.exit(f"main {event} {label}: {active}, want {want}")

# the push and scheduled checks in three runs of their own (queue, window, scheduled), side by side
if mode == "queue":
    for event in ("push", "workflow_dispatch", "schedule"):
        check(event, set(), recent=[run("push", 0, id=2), run(event)], cli=event == "push")
    for field, value in (("head_sha", base), ("status", "in_progress"), ("event", "push"),
                         ("conclusion", "failure"), ("name", "other workflow"),
                         ("head_branch", "gh-readonly-queue/other/pr-1"), ("head_branch", "main")):
        check(field, full, mq={**group, field: value})
    check("API error", full, mq=None, cli=True)
    check("other branch", full, ref="refs/heads/topic", cli=True)
elif mode == "window":
    check("only no-op runs", verified, recent=[run("push", id=2)])
    check("skipped writers", verified, succeeded=[])
    check("wrong branch", verified, recent=[run("push", head_branch="topic")])
    check("expired", verified - {"ui_mac", "ui_offline", "ui_win"}, recent=[run("schedule", 4)])
    check("expired 24h", verified, recent=[run("schedule", 24)])
    check("unavailable commit", verified, recent=[run("push", head_sha="0" * 40)])
    check("Linux only", verified - {"updater"}, succeeded=[linux])
    check("macOS only", verified - {"ui_mac"}, succeeded=[mac])
    check("offline only", verified - {"ui_offline"}, succeeded=[offline])
    check("win only", verified - {"ui_win"}, succeeded=[win])
    check("all three UI writers", verified - {"ui_mac", "ui_offline", "ui_win"}, succeeded=[mac, offline, win])
    history = [run("push", 2, id=3), warm]
    check("separate UI runs", verified - {"ui_mac", "ui_offline", "ui_win"}, recent=history, succeeded=[mac], older=[offline, win])
    check("independent windows", verified - {"ui_mac", "ui_offline", "ui_win", "updater"}, recent=history, succeeded=[linux], older=[mac, offline, win])
    check("newest writer wins", verified, recent=[*history[:1], run("push", head_sha="0"*40)], older=writers)

    check("main list unavailable", verified, recent=None)
    interrupted = [warm, run("push", 2, id=4), run("push", 3, id=3)]
    check("jobs API fails mid-scan", verified - {"updater"}, recent=interrupted, succeeded=[linux], older=writers)
    if server.lookups != ["runs/1/jobs", "runs/4/jobs"]:
        sys.exit(f"expected a single scan stopping on error, got {server.lookups}")
    check("scan cap", verified, recent=[run("push", id=2)] * 30 + [run("push", 2)])
    if len(server.lookups) != 30 or len(server.clients) != 1:
        sys.exit("main lookup must stop at 30 job lists on one HTTP connection")

    # Raise at the same boundary as the HTTP client's deadline, without a real 20-second stall.
    reuse = entry["reuse"]
    def timeout_api(path):
        if "event=merge_group" in path:
            return {"workflow_runs": [group]}
        if "branch=main" in path:
            return {"workflow_runs": interrupted}
        if path.startswith("runs/1/"):
            return jobs([linux])
        raise TimeoutError("deadline")
    if reuse(head, False, verified, timeout_api, datetime.now(timezone.utc)) != {"browser", "leak_long", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "ui_mac_pr", "ui_win_pr", "updater"}:
        sys.exit("timeout discarded a queue proof or an earlier cache hit")
elif mode == "scheduled":
    same = [run("schedule", 23, head_sha=head)]
    check("same SHA", set(), event="schedule", recent=same, cli=True)
    check("partial", scheduled - {"ui_mac", "ui_offline", "ui_win"}, event="schedule", recent=same, succeeded=[mac, offline, win], cli=True)
    check("partial UI", scheduled - {"ui_mac"}, event="schedule", recent=same, succeeded=[mac])
    check("unavailable base", scheduled, event="schedule", recent=[run("push", head_sha="0" * 40)])
    check("expired", scheduled, event="schedule", recent=[run("push", 24, head_sha=head)])
    check("API failure", scheduled, event="schedule", recent=None)
    check("missing token", scheduled, event="schedule", recent=same, token="", cli=True)
elif mode.startswith("cooldown-"):
    # Explicit fixed clock for exact minute-boundary assertions on push: main.
    # mode = cooldown-<minutes>:<kind> where kind in {shared, win, mac, linux, nodrift}
    spec, _ = mode[len("cooldown-"):].split(":", 1)
    mins = int(spec)
    now = datetime(2026, 12, 23, 12, 0, 0, tzinfo=timezone.utc)
    def mk_api(age_mins, writer_list=writers, newer=None):
        rows = []
        if newer is not None:
            rows.append(newer)
        created_ts = (now - timedelta(minutes=age_mins)).strftime("%Y-%m-%dT%H:%M:%SZ")
        rows.append(dict(name="CI (Native UI & Updater)", event="push", head_sha=base,
                         head_branch="main", status="completed", conclusion="success", id=10,
                         created_at=created_ts))
        def api(path):
            if "event=merge_group" in path:
                return {"workflow_runs": [group]}
            if "branch=main" in path:
                return {"workflow_runs": rows}
            if path == "runs/10/jobs?per_page=100":
                return jobs(writer_list)
            if newer is not None and path == f"runs/{newer['id']}/jobs?per_page=100":
                return jobs(newer["_writers"])
            raise KeyError(path)
        return api
    reuse_fn = entry["reuse"]
    def active_at(age_mins, newer=None):
        skipped = reuse_fn(head, False, verified, mk_api(age_mins, newer=newer), now)
        return verified - skipped
    kind = mode.split(":", 2)[1]
    if kind == "shared":
        if mins == 29:
            want = set()
        elif mins in (30, 59):
            want = {"ui_win"}
        elif mins in (60, 119):
            want = {"ui_offline", "ui_win"}
        elif mins == 120:
            want = {"ui_offline", "ui_win", "ui_mac"}
        else:
            sys.exit(f"unexpected cooldown-shared minute {mins}")
    elif kind == "win":
        want = {"ui_offline", "ui_win"} if mins >= 60 else ({"ui_win"} if mins >= 30 else set())
    elif kind == "mac":
        want = {"ui_offline", "ui_mac"} if mins >= 120 else ({"ui_offline"} if mins >= 60 else set())
    elif kind == "linux":
        want = {"ui_offline"} if mins >= 60 else set()
    elif kind == "nodrift":
        want = set()
    else:
        sys.exit(f"unexpected cooldown kind {kind}")
    mode_parts = mode.split(":", 2)
    if len(mode_parts) == 3 and mode_parts[2].startswith(("engine/overlay/", "engine/patches/", "engine/scripts/verify-m159-headers.mjs")):
        want.add("patch_cold")
    if mins >= 240:
        want |= {"updater", "updater_win", "installer", "patch_cold"}
    got = active_at(mins)
    if got != want:
        sys.exit(f"cooldown {mode}: got {got}, want {want}")
    if mins == 300 and kind == "nodrift":
        # Non-cooldown groups alone must not fetch job lists for runs past their 4h window.
        job_calls = []
        def no_job_api(path):
            if "event=merge_group" in path:
                return {"workflow_runs": [group]}
            if "branch=main" in path:
                return {"workflow_runs": [dict(
                    name="CI (Native UI & Updater)", event="push", head_sha=base,
                    head_branch="main", status="completed", conclusion="success", id=13,
                    created_at=(now - timedelta(minutes=300)).strftime("%Y-%m-%dT%H:%M:%SZ"),
                )]}
            job_calls.append(path)
            return jobs(writers)
        got_nc = {"updater", "installer"} - reuse_fn(head, False, {"updater", "installer"}, no_job_api, now)
        if got_nc != {"updater", "installer"} or job_calls:
            sys.exit(f"5h non-cooldown push check: got={got_nc} job_calls={job_calls}")
        # Mixed pending: prune expired non-cooldown groups before fetching jobs, keep ui_mac.
        mixed_calls = []
        def mixed_api(path):
            if "event=merge_group" in path:
                return {"workflow_runs": [group]}
            if "branch=main" in path:
                return {"workflow_runs": [dict(
                    name="CI (Native UI & Updater)", event="push", head_sha=base,
                    head_branch="main", status="completed", conclusion="success", id=14,
                    created_at=(now - timedelta(minutes=300)).strftime("%Y-%m-%dT%H:%M:%SZ"),
                )]}
            mixed_calls.append(path)
            return jobs([mac, "Windows Single-File Pion+Invar SFX E2E Smoke"])
        got_mixed = {"ui_mac", "installer"} - reuse_fn(head, False, {"ui_mac", "installer"}, mixed_api, now)
        if got_mixed != {"installer"} or mixed_calls != ["runs/14/jobs?per_page=100"]:
            sys.exit(f"5h mixed push check: got={got_mixed} calls={mixed_calls}")
    if kind == "shared" and mins == 119:
        # Separate OS writer histories: mac refreshed 10m ago, offline+win refreshed 70m ago.
        ts10 = (now - timedelta(minutes=10)).strftime("%Y-%m-%dT%H:%M:%SZ")
        ts70 = (now - timedelta(minutes=70)).strftime("%Y-%m-%dT%H:%M:%SZ")
        def sep_api(path):
            if "event=merge_group" in path:
                return {"workflow_runs": [group]}
            if "branch=main" in path:
                return {"workflow_runs": [
                    dict(name="CI (Native UI & Updater)", event="push", head_sha=base,
                         head_branch="main", status="completed", conclusion="success", id=11, created_at=ts10),
                    dict(name="CI (Native UI & Updater)", event="push", head_sha=base,
                         head_branch="main", status="completed", conclusion="success", id=12, created_at=ts70),
                ]}
            if path == "runs/11/jobs?per_page=100":
                return jobs([mac])
            if path == "runs/12/jobs?per_page=100":
                return jobs([offline, win, linux, "Pion Updater Tests (Windows)",
                             "Windows Single-File Pion+Invar SFX E2E Smoke", "Patch Manifest Cold Check"])
            raise KeyError(path)
        got_sep = verified - reuse_fn(head, False, verified, sep_api, now)
        if got_sep != {"ui_offline", "ui_win"}:
            sys.exit(f"separate OS cooldown histories: got {got_sep}, want {{'ui_offline', 'ui_win'}}")
elif mode.startswith("schedule-"):
    wanted = set(filter(None, mode.split("-")[1:]))
    check(mode, wanted, event="schedule", recent=[run("push", 23)])
    check("expired " + mode, scheduled, event="schedule", recent=[run("push", 24)])
elif mode.startswith("group-push-"):
    group_list = set(mode.split(":", 1)[0][len("group-push-"):].split("+"))
    if "ui_mac" in group_list or "ui_win" in group_list:
        now = datetime(2026, 12, 23, 12, 0, 0, tzinfo=timezone.utc)
        ts10 = (now - timedelta(minutes=10)).strftime("%Y-%m-%dT%H:%M:%SZ")
        recent10 = [dict(name="CI (Native UI & Updater)", event="push", head_sha=base,
                         head_branch="main", status="completed", conclusion="success", id=1, created_at=ts10)]
        server.mq = {"workflow_runs": [group]}
        server.main = {"workflow_runs": recent10}
        server.jobs = {"runs/1/jobs": jobs(writers)}
        got10 = verified - entry["reuse"](head, False, verified, lambda p: (
            server.mq if "event=merge_group" in p else server.main if "branch=main" in p else server.jobs[p.split("?")[0]]
        ), now)
        if got10 != group_list:
            sys.exit(f"main push {mode} at 10m: {got10}, want {group_list}")
        want60 = group_list if mode.split(":", 1)[1].startswith("installer/ui/") else group_list | {"ui_offline"}
        check(mode + " at 60m", want60)
    else:
        check(mode, group_list)
    check(mode + " without queue proof", full, mq=None, cli=True)
else:
    check(mode, verified)
    check(mode + " without queue proof", full, mq=None, cli=True)
server.shutdown()
server.server_close()
PYTEST
}
MAIN_RUNS=()
main_case() { # <head> <mode>: check_main in the background, each with its own Actions stub
  check_main "$@" &
  MAIN_RUNS+=("$!")
}
CI_HEAD="$(commit_paths .github/workflows/ci.yml)"
for MODE in queue window scheduled; do
  main_case "${CI_HEAD}" "${MODE}"
done
main_case "$(commit_paths docs/guide.md)" schedule-
main_case "$(commit_paths ui/packages/zan_shell/src/sidebar.pion)" schedule-ui_mac-ui_offline-ui_win
main_case "$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_stub.cc)" schedule-ui_mac-ui_offline-ui_win-patch_cold
main_case "$(commit_paths ui/native/zan_remote_win.cpp)" schedule-ui_offline-ui_win
main_case "$(commit_paths ui/scripts/run_win_ci.py)" schedule-ui_offline-ui_win
main_case "$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_win_flyout_region.h)" schedule-ui_offline-ui_win-patch_cold
main_case "$(commit_paths ui/native/zan_remote.m)" schedule-ui_mac-ui_offline
main_case "$(commit_paths ui/scripts/build-mac-gpu.sh)" schedule-ui_mac-ui_offline
main_case "$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm)" schedule-ui_mac-ui_offline-patch_cold
main_case "$(commit_paths ui/packages/frame_log/desktop_linux.cpp)" schedule-ui_offline
main_case "$(commit_paths installer/ui/src/main.pion)" schedule-installer
main_case "$(commit_paths updater/pion/src/launcher.pion)" schedule-updater_win-installer
main_case "$(commit_paths engine/VERSION)" schedule-patch_cold
main_case "$(commit_paths engine/scripts/verify-m159-headers.mjs)" schedule-patch_cold
main_case "$(commit_paths engine/patches/0001-startup-and-crash.patch)" schedule-patch_cold
main_case "$(commit_paths ui/deps.env)" schedule-ui_mac-ui_offline-ui_win-installer-updater_win
SIDEBAR_HEAD="$(commit_paths .github/workflows/ci.yml ui/packages/zan_shell/src/sidebar.pion)"
for MINS in 29 30 59 60 119 120; do
  main_case "${SIDEBAR_HEAD}" "cooldown-${MINS}:shared"
done
for WIN_ONLY in ui/native/zan_remote_win.cpp ui/scripts/run_win_ci.py ui/scripts/build-win-gpu.py \
  ui/scripts/remote_win_gpu_test.cpp ui/scripts/real_browser/windows.py ui/packages/frame_log/desktop_win.cpp \
  engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc engine/overlay/chrome/browser/ui/zan/zan_win_flyout_region.h \
  engine/overlay/gpu/command_buffer/service/shared_image/zan/zan_d3d11.cc; do
  main_case "$(commit_paths .github/workflows/ci.yml "${WIN_ONLY}")" "cooldown-150:win:${WIN_ONLY}"
done
for MAC_ONLY in ui/native/zan_remote.m ui/scripts/build-mac-gpu.sh ui/scripts/appkit_smoke.m \
  ui/scripts/remote_test.sh ui/scripts/little_zan_present_test.mm ui/scripts/real_browser/mac.py \
  ui/packages/frame_log/desktop_mac.mm engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm \
  engine/overlay/chrome/browser/ui/zan/zan_mac_menu_policy.h \
  engine/overlay/gpu/command_buffer/service/shared_image/zan/zan_metal.mm; do
  main_case "$(commit_paths .github/workflows/ci.yml "${MAC_ONLY}")" "cooldown-150:mac:${MAC_ONLY}"
done
main_case "$(commit_paths .github/workflows/ci.yml ui/packages/frame_log/desktop_linux.cpp)" "cooldown-150:linux:desktop_linux"
main_case "${CI_HEAD}" "cooldown-150:nodrift"
main_case "$(commit_paths .github/workflows/ci.yml ui/native/zan_remote_win.cpp)" "cooldown-300:win:5h-win-only"
main_case "$(commit_paths .github/workflows/ci.yml ui/native/zan_remote.m)" "cooldown-300:mac:5h-mac-drift"
main_case "${CI_HEAD}" "cooldown-300:nodrift"
for input in ui/deps.env installer/deps.env updater/pion/pion.toml updater/pion/pion.lock; do
  main_case "$(commit_paths .github/workflows/ci.yml "${input}")" "${input}"
done
for input in engine/VERSION engine-manifest.json engine/patches/manifest.json \
  engine/scripts/verify-m159-headers.mjs engine/patches/0001-startup-and-crash.patch; do
  main_case "$(commit_paths .github/workflows/ci.yml "${input}")" "group-push-patch_cold:${input}"
done
main_case "$(commit_paths .github/workflows/ci.yml engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_stub.cc)" \
  "cooldown-10:nodrift:engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_stub.cc"
for input in ui/packages/shell_ui/pion.lock ui/packages/zan_shell/pion.lock; do
  main_case "$(commit_paths .github/workflows/ci.yml "${input}")" "group-push-ui_mac+ui_win:${input}"
done
for input in ui/scripts/deps-icons.sh ui/scripts/icon_map.txt; do
  main_case "$(commit_paths .github/workflows/ci.yml "${input}")" "group-push-ui_mac+ui_win+ui_offline:${input}"
done
main_case "$(commit_paths .github/workflows/ci.yml installer/ui/src/main.pion)" "group-push-ui_mac:installer/ui/src/main.pion"
# every check waited for before any failure is told (none left writing to WORK when it goes)
MAIN_FAILED=0
for MAIN_RUN in "${MAIN_RUNS[@]}"; do
  if wait "${MAIN_RUN}"; then
    PASS_COUNT=$((PASS_COUNT + 1))
  else
    MAIN_FAILED=$((MAIN_FAILED + 1))
  fi
done
if [[ "${MAIN_FAILED}" -gt 0 ]]; then
  fail "${MAIN_FAILED} check(s) of the main classifier failed (above)"
fi

}

# The parts run side by side, each in a subshell with a PASS_COUNT of its own and its output kept apart, shown in
# order once all have ended; one that fails fails the whole.
PARTS=(part_paths part_paths_more part_held part_queue_cold part_workflows part_judge part_main)
PART_PIDS=()
for PART in "${PARTS[@]}"; do
  (PASS_COUNT=0; SECONDS=0; "${PART}"; echo "${PASS_COUNT}" > "${WORK}/${PART}.passed"
    echo "test-classify-ci-changes: ${PART}: ${PASS_COUNT} checks in ${SECONDS}s") > "${WORK}/${PART}.log" 2>&1 &
  PART_PIDS+=("$!")
done
FAILED_PARTS=()
for i in "${!PARTS[@]}"; do
  if ! wait "${PART_PIDS[$i]}" || [[ ! -s "${WORK}/${PARTS[$i]}.passed" ]]; then
    FAILED_PARTS+=("${PARTS[$i]}")
  fi
  cat "${WORK}/${PARTS[$i]}.log" >&2
done
if [[ "${#FAILED_PARTS[@]}" -gt 0 ]]; then
  fail "${FAILED_PARTS[*]} failed (above)"
fi
for PART in "${PARTS[@]}"; do
  PASS_COUNT=$((PASS_COUNT + $(cat "${WORK}/${PART}.passed")))
done
BULK_BYTES="$(cat "${WORK}/bulk_bytes")"
echo "test-classify-ci-changes: PASS (${PASS_COUNT} checks, bulk_bytes=${BULK_BYTES})"
