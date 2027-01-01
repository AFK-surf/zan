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
mkdir -p "${REPO}/ui/scripts"
git -C "${REPO}" init -q
git -C "${REPO}" config user.name "Test"
git -C "${REPO}" config user.email "test@example.com"
git -C "${REPO}" config gc.auto 0
printf 'init\n' > "${REPO}/README.md"
cp "${ROOT}/ui/scripts/verify-native-ui.sh" "${REPO}/ui/scripts/verify-native-ui.sh"
git -C "${REPO}" add README.md ui/scripts/verify-native-ui.sh
git -C "${REPO}" commit -q -m "base"
BASE_SHA="$(git -C "${REPO}" rev-parse HEAD)"
FIXTURE="${REPO}"
BASE_INDEX="${WORK}/base.index"
GIT_INDEX_FILE="${BASE_INDEX}" git -C "${REPO}" read-tree "${BASE_SHA}"
DUMMY_BLOB="$(printf 'change fixture\n' | git -C "${REPO}" hash-object -w --stdin)"
STUB_CXX="${WORK}/stub-cxx"
printf '#!/bin/sh\nif [ "$1" = --version ]; then echo clang; exit 0; fi\nexit 0\n' > "${STUB_CXX}"
chmod +x "${STUB_CXX}"

PASS_COUNT=0
PART=main
fail() {
  echo "test-classify-ci-changes: FAIL: $*" >&2
  exit 1
}

commit_paths() { # <path>...: print a commit on ${PARENT:-BASE_SHA} that adds a line to each path (no checkout)
  local parent="${PARENT:-${BASE_SHA}}" index rel entry mode blob tree
  local -a updates=()
  index="${WORK}/idx.${PART}.${BASHPID:-$$}"
  if [[ "${parent}" == "${BASE_SHA}" ]]; then
    cp "${BASE_INDEX}" "${index}"
  else
    rm -f "${index}"
    GIT_INDEX_FILE="${index}" git -C "${REPO}" read-tree "${parent}"
  fi
  for rel in "$@"; do
    if [[ "${parent}" == "${BASE_SHA}" && "${rel}" != "README.md" && "${rel}" != "ui/scripts/verify-native-ui.sh" ]]; then
      updates+=(--cacheinfo "100644,${DUMMY_BLOB},${rel}")
      continue
    fi
    entry="$(GIT_INDEX_FILE="${index}" git -C "${REPO}" ls-files -s -- ":(literal)${rel}")"
    mode=100644 blob=""
    [[ -n "${entry}" ]] && read -r mode blob _ <<< "${entry}"
    if [[ -n "${blob}" ]]; then
      blob="$({ git -C "${REPO}" cat-file blob "${blob}"; printf 'change %s\n' "${rel}"; } | git -C "${REPO}" hash-object -w --stdin)"
    else
      blob="${DUMMY_BLOB}"
    fi
    GIT_INDEX_FILE="${index}" git -C "${REPO}" update-index --add --cacheinfo "${mode},${blob},${rel}"
  done
  (( ${#updates[@]} )) && GIT_INDEX_FILE="${index}" git -C "${REPO}" update-index --add "${updates[@]}"
  tree="$(GIT_INDEX_FILE="${index}" git -C "${REPO}" write-tree)"
  git -C "${REPO}" commit-tree "${tree}" -p "${parent}" -m "change fixture"
}

own_tree() {
  REPO="${WORK}/tree-$1"
  git -C "${FIXTURE}" worktree add -q --detach "${REPO}" "${BASE_SHA}"
}

run_classifier() { # <event> <pr_base> <push_before> <head_sha> <out_file>
  local event="$1" pr_base="$2" push_before="$3" head_sha="$4" out_file="$5" mg_base=""
  if [[ "${event}" == "merge_group" ]]; then mg_base="${pr_base}"; pr_base=""; fi
  : > "${out_file}"
  EVENT_NAME="${event}" PR_BASE_SHA="${pr_base}" PUSH_BEFORE_SHA="${push_before}" \
    MERGE_GROUP_BASE_SHA="${mg_base}" HEAD_SHA="${head_sha}" REPO_DIR="${REPO}" \
    GITHUB_OUTPUT="${out_file}" bash "${SCRIPT}" 2>/dev/null
}

assert_case() {
  local name="$1" event="$2" pr_base="$3" push_before="$4" head_sha="$5"
  local want_updater="$6" want_installer="$7" want_ui="$8" want_browser="$9"
  local want_leak_long="${10:-false}" want_ui_win_pr="${11:-false}" want_updater_mac="${12:-auto}"
  local want_ui_mac_pr="${13:-false}" want_updater_win_sfx_pr="${14:-false}" want_mobile="${15:-false}"
  local want_browser_full="${16:-false}" want_run_extended_smoke="${17:-false}"
  local want_updater_win_updater="${18:-auto}" want_updater_win_sync="${19:-auto}" want_sfx="${20:-auto}"
  if [[ "${want_updater_mac}" == "auto" ]]; then
    if [[ "${event}" == "push" || "${event}" == "workflow_dispatch" ]]; then want_updater_mac=true; else want_updater_mac=false; fi
  fi
  local want_updater_win="${want_updater}"
  if [[ "${want_updater}" == "linux" ]]; then want_updater=true; want_updater_win=false
  elif [[ "${want_updater}" == "windows" ]]; then want_updater=false; want_updater_win=true; fi
  if [[ "${want_updater_win_updater}" == "auto" ]]; then want_updater_win_updater="${want_updater_win}"; fi
  if [[ "${want_updater_win_sync}" == "auto" ]]; then
    if [[ "${want_updater_win}" == "true" && ( "${event}" == "push" || "${event}" == "schedule" || "${event}" == "workflow_dispatch" ) ]]; then
      want_updater_win_sync=true
    else
      want_updater_win_sync=false
    fi
  fi
  if [[ "${want_updater_win}" == "true" && ( "${event}" == "push" || "${event}" == "schedule" || "${event}" == "workflow_dispatch" ) ]]; then
    want_updater_win_updater=true
    want_updater_win_sync=true
  fi
  if [[ "${want_sfx}" == "auto" ]]; then
    if [[ "${event}" == "schedule" ]]; then want_sfx=false
    else want_sfx="${want_updater_win}"; fi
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
  [[ "$cold" == 1 ]] || fail "${name}: patch_cold missing, duplicated or malformed:
$(<"$out_file")"
  local want_ui_mac="${want_ui}" want_ui_offline="${want_ui}" want_ui_win="${want_ui}"
  if [[ "${want_ui}" == "offline" ]]; then
    want_ui_mac=false
    want_ui_offline=true
    want_ui_win=false
  fi
  printf -v want 'updater=%s\nupdater_win=%s\nupdater_win_updater=%s\nupdater_win_sync=%s\nupdater_win_sfx=%s\nupdater_win_sfx_pr=%s\nupdater_mac=%s\ninstaller=%s\nui_mac=%s\nui_mac_pr=%s\nui_offline=%s\nui_win=%s\nui_win_pr=%s\nbrowser=%s\nbrowser_full=%s\nrun_extended_smoke=%s\nleak_long=%s\nmobile=%s\n' \
    "${want_updater}" "${want_updater_win}" "${want_updater_win_updater}" "${want_updater_win_sync}" "$want_sfx" "${want_updater_win_sfx_pr}" "${want_updater_mac}" \
    "${want_installer}" "${want_ui_mac}" "${want_ui_mac_pr}" "${want_ui_offline}" "${want_ui_win}" "${want_ui_win_pr}" \
    "${want_browser}" "${want_browser_full}" "${want_run_extended_smoke}" "${want_leak_long}" "${want_mobile}"
  [[ "${got}" == "${want}" ]] || fail "${name}: got:
${got}
want:
${want}"
  PASS_COUNT=$((PASS_COUNT + 1))
}

assert_flags() { # <label> <events_csv> <flags_space> <head_sha>
  local label="$1" events="$2" flags="$3" head_sha="$4"
  local u=false inst=false ui=false br=false bf=false es=false ll=false wp=false um=auto mp=false sp=false mob=false tok ev
  local uwu=auto uws=auto sfx=auto
  for tok in ${flags}; do
    case "${tok}" in
      -) ;;
      all) u=true inst=true ui=true br=true bf=true es=true ll=true wp=true um=true mp=true sp=true mob=true uwu=true uws=true sfx=true ;;
      -leak_long) ll=false ;;
      -mobile) mob=false ;;
      -browser_full) bf=false ;;
      -run_extended_smoke) es=false ;;
      updater) u=true ;; linux) u=linux ;; windows) u=windows ;;
      sync) u=true uwu=false uws=true sfx=false ;;
      updater_win_sync) uws=true ;;
      updater_win_updater) uwu=true ;;
      updater_win_sfx) sfx=true ;;
      installer) inst=true ;; ui) ui=true ;; ui_offline) ui=offline ;; browser) br=true ;; browser_full) bf=true ;; run_extended_smoke) es=true ;; leak_long) ll=true ;;
      ui_win_pr) wp=true ;; updater_mac) um=true ;; updater_mac=false) um=false ;;
      ui_mac_pr) mp=true ;; updater_win_sfx_pr) sp=true ;; mobile) mob=true ;;
      *) fail "unknown flag token '${tok}' in ${label}" ;;
    esac
  done
  local IFS=,
  for ev in ${events}; do
    case "${ev}" in
      pr) assert_case "${label}[pr]" pull_request "${BASE_SHA}" "" "${head_sha}" "$u" "$inst" "$ui" "$br" "$ll" "$wp" "$um" "$mp" "$sp" "$mob" "$bf" "$es" "$uwu" "$uws" "$sfx" ;;
      push) assert_case "${label}[push]" push "" "${BASE_SHA}" "${head_sha}" "$u" "$inst" "$ui" "$br" "$ll" "$wp" "$um" "$mp" "$sp" "$mob" "$bf" "$es" "$uwu" "$uws" "$sfx" ;;
      mg) assert_case "${label}[mg]" merge_group "${BASE_SHA}" "" "${head_sha}" "$u" "$inst" "$ui" "$br" "$ll" "$wp" "$um" "$mp" "$sp" "$mob" "$bf" "$es" "$uwu" "$uws" "$sfx" ;;
      *) fail "unknown event '${ev}' in ${label}" ;;
    esac
  done
}

check_table() { # reads "label | events | flags | path..." lines from stdin
  local label events flags paths_str
  while IFS='|' read -r label events flags paths_str; do
    label="${label#"${label%%[![:space:]]*}"}"; label="${label%"${label##*[![:space:]]}"}"
    [[ -z "${label}" || "${label}" == \#* ]] && continue
    events="${events// /}"
    local -a paths=()
    read -r -a paths <<< "${paths_str}"
    assert_flags "${label}" "${events}" "${flags}" "$(commit_paths "${paths[@]}")"
  done
}

part_paths() { # data-driven path routing matrix + macOS updater branch scan + special chars + ABI rename
check_table <<'EOF'
docs-and-site              | pr,push   | -                                                | docs/architecture.md site/index.html scripts/site/build.mjs CHANGELOG.md LICENSE .gitignore .github/workflows/pages.yml
mobile-core-only           | pr,push,mg| mobile                                           | mobile/packages/mobile_core/src/omnibox.pion
mobile-deps-and-lock       | pr,push,mg| mobile                                           | mobile/deps.env mobile/pion.toml mobile/pion.lock
mobile-and-ui-mixed        | pr,push,mg| ui browser mobile                                | mobile/packages/zan_mobile_app/src/main.pion ui/packages/zan_shell/src/sidebar.pion
mobile-and-updater-mixed   | pr,push,mg| updater installer updater_mac mobile             | mobile/packages/mobile_core/src/omnibox.pion updater/pion/src/manifest.pion
mobile-and-unknown-mixed   | pr,push,mg| all -leak_long                                   | mobile/packages/mobile_core/src/tabs.pion unknown-root-config.toml
mobile-docs-md-only        | pr,push   | -                                                | mobile/AGENTS.md
ios-testflight-workflow    | pr,push,mg| mobile                                           | .github/workflows/ios-testflight.yml
pr-redlines-yml            | pr,push   | linux                                            | .github/workflows/pr-redlines.yml
classifier-self            | pr        | linux                                            | .github/scripts/classify-ci-changes.sh .github/scripts/test-classify-ci-changes.sh
updater-no-ui              | pr,push   | updater installer updater_mac                    | updater/pion/src/manifest.pion
updater-mac-platform       | pr,mg,push| updater installer ui updater_mac                 | updater/pion/src/platform_mac.pion
updater-mac-platform-test  | mg        | updater installer ui updater_mac                 | updater/pion/src/platform_mac_test.pion
updater-client-no-ui       | push      | updater installer                                | updater/pion/src/machine_client.pion
updater-res                | push      | updater installer                                | updater/pion/res/updater.rc
installer-no-ui            | pr        | updater installer                                | installer/ui/src/main.pion
sync-pion                  | pr,mg,push| sync mobile                                      | sync/pion/src/main.pion sync/pion/core/src/merge.pion
sync-pion-core-only        | pr,push,mg| sync mobile                                      | sync/pion/core/src/schema.pion
sync-pion-cli-only         | pr,push,mg| sync                                             | sync/pion/cli/src/main.pion
sync-and-updater-mixed     | pr,mg,push| updater updater_win_updater updater_win_sync updater_win_sfx installer updater_mac | sync/pion/src/main.pion updater/pion/src/manifest.pion
sync-and-ui-mixed          | pr,mg     | sync ui browser                                  | sync/pion/src/main.pion ui/packages/zan_shell/src/sidebar.pion
sync-and-deps-mixed        | pr,mg,push| all -mobile                                      | sync/pion/src/main.pion ui/deps.env
release-native-host-check  | pr,push   | linux ui browser                                 | scripts/release/native-host-check.mjs
win-pion-env-ps1           | pr,mg,push| updater updater_win_updater updater_win_sync updater_win_sfx installer | scripts/release/win-pion-env.ps1
win-pion-build             | push      | updater installer                                | scripts/release/win-pion-build.mjs
release-drill-py           | pr        | updater installer                                | scripts/release/adr010_real_upgrade_drill.py
release-zan-ico            | push      | updater installer                                | scripts/release/zan.ico
ui-deps-env                | pr,push,mg| all -mobile                                      | ui/deps.env
ui-zan-shell-lock          | pr,push,mg| ui browser browser_full run_extended_smoke leak_long ui_mac_pr ui_win_pr | ui/packages/zan_shell/pion.lock
icon-pack                  | pr        | linux installer ui browser                       | ui/scripts/icon_map.txt ui/scripts/icon_pack_empty/pack.pion.in
ui-zan-shell               | pr,mg     | ui browser                                       | ui/packages/zan_shell/src/sidebar.pion
ui-onboarding-cat-metal    | pr,push,mg| ui browser mobile                                | ui/packages/zan_shell/src/onboarding_cat.metal
ui-other-metal-no-mobile   | pr,push,mg| ui browser                                       | ui/packages/zan_shell/src/other.metal
readme-md-no-mobile        | pr,push,mg| -                                                | README.md
ui-frame-log               | pr        | ui browser leak_long                             | ui/packages/frame_log/desktop_mac.mm
ui-proto                   | pr        | ui browser                                       | ui/packages/proto/ui_contracts.pion
ui-verify-script           | pr        | linux ui browser leak_long                       | ui/scripts/verify-native-ui.sh
ui-check-pr-budget         | pr        | linux ui browser                                 | ui/scripts/check-pr-budget.sh
engine-invar-abi           | pr,push,mg| linux ui browser browser_full leak_long          | engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h
engine-diag-abi            | pr,push,mg| linux ui browser browser_full                    | engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h
engine-next-abi            | pr,mg     | linux ui browser browser_full                    | engine/overlay/chrome/browser/ui/zan/zan_next_abi.h
engine-remote-api          | pr,mg     | linux ui browser browser_full                    | engine/overlay/chrome/browser/ui/zan/zan_remote_api.h
engine-remote-win-api      | pr,mg     | linux ui browser browser_full ui_win_pr          | engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h
engine-drm-webview-api     | pr,mg     | linux ui browser browser_full                    | engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h
engine-gpu-api             | pr,mg     | linux ui browser browser_full                    | engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h
engine-session-placement   | pr        | linux ui                                         | engine/overlay/chrome/browser/ui/zan/zan_session_placement.cc
engine-crash-recovery      | push      | linux ui                                         | engine/overlay/chrome/browser/ui/zan/zan_crash_recovery.cc
engine-sync-engine         | pr,push,mg| linux ui browser                                 | engine/scripts/sync-engine.mjs
engine-manifest            | pr,mg     | linux ui browser browser_full run_extended_smoke | engine-manifest.json
engine-version             | pr,push,mg| linux ui browser                                 | engine/VERSION
engine-src-with-offline    | pr        | linux ui ui_win_pr                               | engine/overlay/chrome/browser/ui/zan/BUILD.gn engine/overlay/chrome/browser/ui/zan/zan_inset_corner_masks.cc engine/patches/0004-sidebar-and-frame.patch engine/scripts/patch-manifest.mjs ui/scripts/compact_header_policy_test.py
engine-src-and-e2e         | pr,mg     | linux ui browser browser_full                    | engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc engine/scripts/e2e-real-engine.mjs
engine-src-and-ui          | pr        | linux ui browser                                 | engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc ui/packages/zan_shell/src/sidebar.pion
engine-src-and-updater     | pr        | updater installer ui updater_mac                 | engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc updater/pion/src/update_command.pion
offline-test-win-layout    | pr,push   | ui ui_win_pr                                     | ui/scripts/win_layout_policy_test.cc
offline-test-and-real      | pr,mg     | ui browser browser_full run_extended_smoke       | ui/scripts/store_io_test.py ui/scripts/real_browser/profiles.py
real-browser-multi-profile-sync     | pr,mg | ui_offline                                  | ui/scripts/real_browser/multi_profile_sync_e2e.py
real-browser-pin-sync-two-profiles  | pr,mg | ui_offline                                  | ui/scripts/real_browser/pin_sync_two_profiles.py
real-browser-sync-five-scopes       | pr,mg | ui_offline                                  | ui/scripts/real_browser/sync_five_scopes_e2e.py
real-browser-offline-unit-test      | pr,mg | ui_offline                                  | ui/scripts/real_browser/foo_test.py
real-browser-offline-win-unit-test  | pr,mg | ui_offline                                  | ui/scripts/real_browser/foo_win_test.py
real-browser-sync-plus-ext-smoke    | pr,mg | ui browser browser_full run_extended_smoke  | ui/scripts/real_browser/multi_profile_sync_e2e.py ui/scripts/real_browser/extended_smoke.py
real-browser-sync-plus-sidebar      | pr,mg | ui browser                                  | ui/scripts/real_browser/sync_five_scopes_e2e.py ui/packages/zan_shell/src/sidebar.pion
offline-test-and-deps      | pr        | all -mobile                                      | ui/scripts/store_io_test.py ui/deps.env
fail-closed-unknown-root   | pr        | all -leak_long                                   | unknown-root-config.toml
fail-closed-new-action     | push      | all -leak_long                                   | .github/actions/new-browser-action/action.yml
fail-closed-release-yml    | pr        | all -leak_long                                   | .github/workflows/release.yml
leak-short-engine-neigh    | pr        | linux ui                                         | engine/overlay/chrome/browser/ui/zan/zan_invar_abi.hh
leak-long-among-others     | pr        | updater installer ui browser leak_long updater_mac updater_win_sfx_pr | docs/notes.md updater/pion/pion.toml ui/packages/zan_shell/src/entry.pion
ui-win-frame-log           | pr        | ui browser leak_long ui_win_pr                   | ui/packages/frame_log/desktop_win.cpp
ui-win-off-ignored-md      | pr        | -                                                | ui/scripts/win_notes.md
ui-win-off-overlay-md      | pr        | -                                                | engine/overlay/chrome/browser/ui/zan/win_notes.md
ui-win-off-md-plus-sidebar | pr        | ui browser                                       | ui/scripts/win_notes.md ui/packages/zan_shell/src/sidebar.pion
ui-build-mac-gpu           | pr,push   | linux ui browser ui_mac_pr                       | ui/scripts/build-mac-gpu.sh
ui-win-off-window-close    | pr        | ui                                               | ui/scripts/window_close_policy_test.cc
ui-win-off-mac-overlay     | pr        | linux ui                                         | engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm
updater-mac-mixed-ui       | pr,mg     | updater installer ui browser updater_mac         | updater/pion/src/manifest.pion ui/packages/zan_shell/src/sidebar.pion
updater-mac-off-deps-icons | pr        | linux installer ui browser                       | ui/scripts/deps-icons.sh
updater-mac-off-release    | pr        | updater installer                                | scripts/release/adr010_real_upgrade_drill.py
ui-mac-popup-pointer-inc   | pr        | ui browser ui_mac_pr                             | ui/scripts/popup_pointer_test.inc
ui-mac-popup-pointer-py    | pr        | ui ui_mac_pr                                     | ui/scripts/popup_pointer_test.py
ui-mac-build-mac-remote    | pr        | ui browser ui_mac_pr                             | ui/scripts/build-mac-remote.sh
sfx-test-win-installer     | pr        | updater installer updater_win_sfx_pr             | scripts/release/test-win-machine-installer.ps1
sfx-package-win-sfx        | pr        | updater installer updater_win_sfx_pr             | scripts/release/package-win-sfx.mjs
sfx-updater-deep-toml      | pr        | updater installer updater_mac updater_win_sfx_pr | updater/pion/sub/deep/pion.toml
sfx-updater-foo-toml-off   | pr        | updater installer updater_mac                    | updater/pion/foo_pion.toml
ordinary-ui-pr-flags-off   | pr        | ui browser                                       | ui/packages/shell_ui/view.pion
EOF

# Every real updater/pion/src/*.pion file branching on "macos" must enable ui on merge_group
while IFS= read -r MAC_PATH; do
  assert_flags "updater-macos-branch:${MAC_PATH}" mg "updater installer ui updater_mac" "$(commit_paths "${MAC_PATH}")"
done < <(git -C "${ROOT}" grep -l -F '"macos"' -- 'updater/pion/src/*.pion')

check_group() { local pfx="$1" evs="$2" flg="$3" p; shift 3; for p in "$@"; do assert_flags "${pfx}:${p}" "${evs}" "${flg}" "$(commit_paths "${p}")"; done; }
check_group engine-src pr "linux ui" \
  engine/overlay/chrome/browser/ui/zan/zan_inset_corner_masks.h engine/overlay/chrome/browser/ui/zan/BUILD.gn \
  engine/overlay/chrome/browser/ui/zan/zan_abi_notes.h engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h.in \
  engine/overlay/chrome/browser/ui/tabs/zan_diag_abi.h engine/overlay/chrome/browser/ui/zan/diag_abi.h \
  engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm engine/overlay/chrome/browser/ui/tabs/tab_strip_model.cc \
  engine/overlay/chrome/app/theme/zan/product_logo.svg engine/patches/0001-startup-and-crash.patch engine/patches/manifest.json \
  engine/scripts/patch-manifest.mjs engine/scripts/patch-manifest.test.mjs \
  "engine/overlay/chrome/browser/ui/zan/嵌入.h" $'engine/overlay/chrome/browser/ui/zan/line1\nline2.h'
check_group engine-browser-full pr,mg "linux ui browser browser_full" \
  engine/scripts/e2e-real-engine.mjs engine/scripts/e2e-cdp-client.mjs engine/scripts/e2e-ax-helper.mjs
check_group engine-browser pr "linux ui browser" \
  engine/scripts/new-tool.mjs engine/scripts/patch-manifest.mjs.bak engine/scripts/patch-manifest-win.mjs \
  engine/scripts/lib/patch-manifest.mjs engine/gn/win.gn engine/patches.txt engine/overlay.txt
check_group ui-special pr,push "ui browser" "ui/packages/zan_shell/src/侧栏.pion" $'ui/packages/zan_shell/src/line1\nline2.pion'
check_group offline-test pr "ui" \
  ui/scripts/store_io_test.py ui/scripts/mru_switcher_host_test.py ui/scripts/address_anchor_policy_test.cc \
  ui/scripts/window_padding_test.cc.in ui/scripts/real_browser_userdata_test.py "ui/scripts/侧栏_test.py" $'ui/scripts/line1\nline2_test.cc'
check_group real-browser-offline-only pr,mg "ui_offline" \
  ui/scripts/real_browser/userdata_test.py ui/scripts/real_browser/pin_sync_two_profiles_test.py \
  ui/scripts/real_browser/win_gpu_fallback_probe_test.py
check_group ui-keeps-browser-full pr,mg "ui browser browser_full run_extended_smoke" \
  ui/scripts/real_browser/profiles.py ui/scripts/real_browser/extended_smoke.py ui/scripts/real_browser/tabs.py \
  ui/scripts/real_browser/layout.py ui/scripts/real_browser/mac.py ui/scripts/real_browser/deep/foo_test.py \
  ui/scripts/real_browser/deep/probe_test.cc
check_group ui-keeps-browser pr "ui browser" \
  ui/scripts/helpers/shared_test.py ui/scripts/appkit_smoke.m ui/scripts/fetch-deps.sh ui/scripts/store_io_test.py.bak \
  ui/scripts/store_io_test.pyc ui/scripts/store_io_tests.py ui/scripts/window_padding_test.cc.inc \
  ui/packages/zan_shell/src/store_test.py ui/scriptsx_test.py
check_group ui-win-narrow-full pr,mg "ui browser browser_full run_extended_smoke ui_win_pr" \
  ui/scripts/real_browser/windows.py
check_group ui-win-narrow pr "ui browser ui_win_pr" \
  ui/scripts/run_win_ci.py ui/scripts/run_win_tests.py ui/scripts/pion_reach_cache.py ui/scripts/win_embed_smoke.c \
  ui/scripts/check_win_sdk_headers.py ui/native/zan_gpu_win.cpp \
  ui/native/zan_gpu_win_api.h ui/native/zan_remote_win.cpp ui/native/zan_remote_win_api.h \
  ui/scripts/build-win-gpu.py ui/scripts/build-win-remote.py
check_group ui-win-offline pr "ui ui_win_pr" \
  ui/scripts/compact_header_policy_test.py ui/scripts/win_remote_input_test.py
check_group ui-win-overlay pr "linux ui ui_win_pr" \
  engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_win.cc \
  engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy.h engine/patches/0005-windows-compact-header.patch
check_group ui-win-off pr "ui browser" \
  ui/packages/zan_shell/src/sidebar.pion ui/scripts/appkit_smoke.m ui/native/zan_gpu.c ui/native/zan_remote.m
check_group updater-mac-on pr "updater installer updater_mac" \
  updater/pion/src/manifest.pion updater/pion/src/machine_client.pion
check_group updater-mac-lock pr "updater installer updater_mac updater_win_sfx_pr" \
  updater/pion/pion.toml updater/pion/pion.lock updater/pion/updater/pion.lock
EMPTY_HEAD="$(git -C "${REPO}" commit-tree "$(git -C "${REPO}" rev-parse "${BASE_SHA}^{tree}")" -p "${BASE_SHA}" -m "empty")"
assert_flags "updater-mac-empty-diff" pr "updater_mac" "${EMPTY_HEAD}"

# Union invariant for mobile + sync: regardless of how sync/* is routed,
# classify(mobile + sync) must equal key-wise logical OR of classify(mobile) and classify(sync).
MOBILE_ONLY_HEAD="$(commit_paths mobile/packages/mobile_core/src/omnibox.pion)"
SYNC_ONLY_HEAD="$(commit_paths sync/pion/src/main.pion)"
MOBILE_SYNC_HEAD="$(commit_paths mobile/packages/mobile_core/src/omnibox.pion sync/pion/src/main.pion)"
for UNION_EV in pull_request merge_group; do
  run_classifier "${UNION_EV}" "${BASE_SHA}" "" "${MOBILE_ONLY_HEAD}" "${WORK}/out.${PART}.m.txt"
  run_classifier "${UNION_EV}" "${BASE_SHA}" "" "${SYNC_ONLY_HEAD}" "${WORK}/out.${PART}.s.txt"
  run_classifier "${UNION_EV}" "${BASE_SHA}" "" "${MOBILE_SYNC_HEAD}" "${WORK}/out.${PART}.ms.txt"
  python3 - "${UNION_EV}" "${WORK}/out.${PART}.m.txt" "${WORK}/out.${PART}.s.txt" "${WORK}/out.${PART}.ms.txt" <<'PY' || fail "mobile+sync union invariant failed (${UNION_EV})"
import sys
ev, fm, fs, fms = sys.argv[1:]
def parse(p):
    d = {}
    for line in open(p, encoding="utf-8"):
        line = line.strip()
        if not line: continue
        k, v = line.split("=", 1)
        if v not in ("true", "false"):
            raise SystemExit(f"{ev}: non-bool output {k}={v!r} in {p}")
        d[k] = v == "true"
    return d
dm, ds, dms = parse(fm), parse(fs), parse(fms)
if dm.keys() != ds.keys() or dm.keys() != dms.keys():
    raise SystemExit(f"{ev}: output key mismatch: {sorted(dm)} vs {sorted(ds)} vs {sorted(dms)}")
if not dms.get("mobile"):
    raise SystemExit(f"{ev}: expected mobile=true in mixed mobile+sync")
for k in sorted(dm):
    want = dm[k] or ds[k]
    if dms[k] != want:
        raise SystemExit(f"{ev}: key {k}: got {dms[k]}, want {want} (mobile={dm[k]}, sync={ds[k]})")
PY
  PASS_COUNT=$((PASS_COUNT + 1))
done
}

part_paths_more() { # renames (--no-renames), >80KB bulk diff, fallbacks, schedule/dispatch, leak_long deep checks
# Rename helper: commit file, git mv to new path (optional append), assert classifier sees old path
assert_rename() { # <tag> <src> <dst> <content> <append> <events_csv> <flags> [reverse_pr]
  local tag="$1" src="$2" dst="$3" content="$4" append="$5" evs="$6" flags="$7" rev="${8:-}"
  own_tree "${tag}"
  mkdir -p "${REPO}/$(dirname -- "${src}")" "${REPO}/$(dirname -- "${dst}")"
  printf '%b' "${content}" > "${REPO}/${src}"
  git -C "${REPO}" add "${src}" && git -C "${REPO}" commit -q -m "add ${tag}"
  local pre post
  pre="$(git -C "${REPO}" rev-parse HEAD)"
  git -C "${REPO}" mv "${src}" "${dst}"
  if [[ -n "${append}" ]]; then printf '%b' "${append}" >> "${REPO}/${dst}"; fi
  git -C "${REPO}" commit -q -a -m "rename ${tag}"
  post="$(git -C "${REPO}" rev-parse HEAD)"
  [[ -z "${append}" || "$(git -C "${REPO}" diff --name-status -M "${pre}" "${post}" | cut -c1)" == "R" ]] || fail "${tag}: git did not see rename"
  local -a ev_arr; local ev
  IFS=, read -ra ev_arr <<< "${evs}"
  for ev in "${ev_arr[@]}"; do BASE_SHA="${pre}" assert_flags "${tag}" "${ev}" "${flags}" "${post}"; done
  [[ -n "${rev}" ]] && BASE_SHA="${post}" assert_flags "${tag}-rev" pr "${flags}" "${pre}"
  REPO="${FIXTURE}"
}
assert_rename abi-rename engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h engine/overlay/chrome/browser/ui/zan/zan_embed_surface.h \
  'typedef struct ZanInvarAbi ZanInvarAbi;\nvoid zan_attach(void);\nvoid zan_detach(void);\nvoid zan_frame(void);\n' '' pr,push "linux ui browser browser_full leak_long"
assert_rename offline-move ui/scripts/probe_test.py ui/scripts/real_browser/probe.py \
  'import unittest\nclass ProbeTest(unittest.TestCase):\n    def test_probe(self): self.assertTrue(True)\n' '' pr "ui browser browser_full run_extended_smoke" rev
assert_rename native-to-docs ui/packages/zan_shell/src/movable.pion docs/moved.txt \
  'pub fn panel() -> Int { 42 }\n' '' pr,push "ui browser"
assert_rename entry-rename ui/packages/zan_shell/src/entry.pion ui/packages/zan_shell/src/embed_entry.pion \
  'fn attach() {}\nfn detach() {}\nfn frame() {}\nfn resize() {}\nfn insets() {}\n' 'fn snapshot() {}\n' pr,push "ui browser leak_long"

# Large batch (>80 KB path list): single ci.yml vs ci.yml + 1,600 docs (zero SIGPIPE)
HEAD_SINGLE="$(commit_paths .github/workflows/ci.yml)"
assert_flags "ci-yml-single" pr,push "all" "${HEAD_SINGLE}"
own_tree bulk
python3 - "${REPO}" <<'PY'
import pathlib, sys
repo = pathlib.Path(sys.argv[1])
(repo / ".github/workflows").mkdir(parents=True, exist_ok=True)
(repo / ".github/workflows/ci.yml").write_text("name: ci\n", encoding="utf-8")
docs = repo / "docs/bulk-generated-documentation-directory-name"
docs.mkdir(parents=True, exist_ok=True)
for i in range(1600):
    (docs / f"doc-entry-{i:04d}-padding-for-pipe-buffer.md").write_text(f"doc {i}\n", encoding="utf-8")
PY
git -C "${REPO}" add .github/workflows/ci.yml docs/bulk-generated-documentation-directory-name
git -C "${REPO}" commit -q -m "ci.yml plus 1600 docs"
HEAD_BULK="$(git -C "${REPO}" rev-parse HEAD)"
BULK_BYTES="$(git -C "${REPO}" diff --no-renames --name-only "${BASE_SHA}" "${HEAD_BULK}" | wc -c | tr -d '[:space:]')"
[[ "${BULK_BYTES}" -ge 80000 ]] || fail "bulk diff fixture too small (${BULK_BYTES} bytes)"
echo "${BULK_BYTES}" > "${WORK}/bulk_bytes"
assert_flags "ci-yml-plus-1600-docs" pr,push "all" "${HEAD_BULK}"
REPO="${FIXTURE}"

# Unreachable/missing push before SHA, schedule crons, workflow_dispatch
HEAD="$(commit_paths docs/only.md)"
for before in "" "0000000000000000000000000000000000000000" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef"; do
  assert_case "push-main-bad-before-${before:-empty}" push "" "${before}" "${HEAD}" true true true true true true auto true true true true true true true true
done
assert_case "schedule-cache-jobs" schedule "" "" "${HEAD}" windows true true false false false
SCHEDULE_CRON="17 */4 * * *" assert_case "schedule-cache-cron" schedule "" "" "${HEAD}" windows true true false false false
out_patrol="${WORK}/out.${PART}.patrol.txt"
SCHEDULE_CRON="47 */4 * * *" run_classifier schedule "" "" "${HEAD}" "${out_patrol}"
want_patrol=$'updater=false\nupdater_win=false\nupdater_win_updater=false\nupdater_win_sync=false\nupdater_win_sfx=false\nupdater_win_sfx_pr=false\nupdater_mac=false\ninstaller=false\nui_mac=true\nui_mac_pr=false\nui_offline=false\nui_win=true\nui_win_pr=false\nbrowser=true\nbrowser_full=false\nrun_extended_smoke=false\nleak_long=true\npatch_cold=false\nmobile=false'
[[ "$(cat "${out_patrol}")" == "${want_patrol}" ]] || fail "schedule-full-patrol mismatch: $(cat "${out_patrol}")"
PASS_COUNT=$((PASS_COUNT + 1))
assert_case "manual-full" workflow_dispatch "" "" "${HEAD}" true true true true true true auto true true true true true true true true

# leak_long: LEAK_LONG_PATHS vs neighbours, special chars, sealed stream, rename, missing/failing verify-native-ui.sh
for LISTED in ui/packages/zan_shell/pion.toml ui/packages/zan_shell/pion.lock ui/packages/shell_ui/pion.toml \
  ui/packages/shell_ui/pion.lock ui/packages/zan_shell/src/entry.pion ui/packages/zan_shell/src/diagnostics.pion \
  ui/packages/zan_shell/src/zan_invar_bridge.c ui/packages/frame_log/pion.toml ui/scripts/appkit_leak_gate.m \
  ui/scripts/appkit_leak_judge.h "ui/packages/frame_log/帧记录.hpp" $'ui/packages/frame_log/line1\nline2.hpp'; do
  dep=""; case "${LISTED}" in ui/packages/*/pion.toml|ui/packages/*/pion.lock) dep="ui_win_pr ui_mac_pr" ;; esac
  if [[ "${LISTED}" == "ui/packages/zan_shell/pion.lock" ]]; then dep="${dep} browser_full run_extended_smoke"; fi
  assert_flags "leak-long:${LISTED}" pr "ui browser leak_long ${dep}" "$(commit_paths "${LISTED}")"
done
for NEIGHBOUR in ui/packages/proto/pion.toml ui/packages/zan_shell/src/entry_test.pion ui/packages/zan_shell/src/view.pion \
  ui/packages/frame_log.md.pion ui/scripts/appkit_smoke.m ui/deps.env.bak $'ui/packages/proto/a\nui/deps.env'; do
  dep=""; case "${NEIGHBOUR}" in ui/packages/*/pion.toml|ui/packages/*/pion.lock) dep="ui_win_pr ui_mac_pr" ;; esac
  HEAD="$(commit_paths "${NEIGHBOUR}")"
  assert_flags "leak-short:${NEIGHBOUR}" pr "ui browser ${dep}" "${HEAD}"
done

gate="${REPO}/ui/scripts/verify-native-ui.sh"
bash "$gate" --leak-long-not-due "$BASE_SHA" "$HEAD" || fail "short standalone diff"
if bash "$gate" --leak-long-not-due "$BASE_SHA" "$HEAD_SINGLE"; then fail "long standalone diff"; fi
stream="$WORK/leak.bin"
printf 'docs/a.md\0\0' > "$stream"
sum="$(cksum < "$stream")"
[[ "$(bash "$gate" --leak-long-from-diff "$stream" "$sum")" == not-due ]] || fail "valid stream"
reject_stream() { if bash "$gate" --leak-long-from-diff "$stream" "$1"; then fail "accepted $2 stream"; fi; }
printf 'docs/b.md\0\0' > "$stream"
reject_stream "$sum" changed
for bytes in '' '\0' 'docs/a.md' 'docs/a.md\0' 'docs/a.md\0\0ui/deps.env\0' 'ui/deps.env\0\0'; do
  printf '%b' "$bytes" > "$stream"
  reject_stream "$(cksum < "$stream")" "$bytes"
done
rm "$stream"
reject_stream "$sum" missing

for BROKEN in missing failing; do
  own_tree "broken-${BROKEN}"
  if [[ "${BROKEN}" == "missing" ]]; then git -C "${REPO}" rm -q ui/scripts/verify-native-ui.sh
  else printf 'exit 1\n' > "${REPO}/ui/scripts/verify-native-ui.sh"; fi
  git -C "${REPO}" commit -q -a -m "verify-native-ui.sh ${BROKEN}"
  BROKEN_SHA="$(git -C "${REPO}" rev-parse HEAD)"
  mkdir -p "${REPO}/docs" && printf 'docs only\n' > "${REPO}/docs/after.md"
  git -C "${REPO}" add docs/after.md && git -C "${REPO}" commit -q -m "docs on top"
  assert_case "pr-leak-long-script-${BROKEN}" pull_request "${BROKEN_SHA}" "" "$(git -C "${REPO}" rev-parse HEAD)" false false false false true
  REPO="${FIXTURE}"
done
}

part_held() { # sections 13-14: real dependency scan held to the repository + routing-changing counterexamples
cat > "${WORK}/held_scan.py" <<'PY'
"""Print `<output>\t<path>` for every file that what <output> switches on reads: held_scan.py <root> [--repository]."""
import ast, posixpath, re, shlex, subprocess, sys

root = sys.argv[1]
listed = subprocess.run(["git", "-C", root, "ls-files", "-z"], check=True, capture_output=True).stdout
tracked = {p for p in listed.decode("utf-8").split("\0") if p}
dirs = {p[:i] for p in tracked for i, c in enumerate(p) if c == "/"}

def text(path):
    try:
        with open(posixpath.join(root, path), encoding="utf-8") as f: return f.read()
    except (OSError, UnicodeDecodeError):
        return ""
slashed = lambda s: re.sub(r"/+", "/", s.replace("\\", "/"))
def known(s, base):
    s, found = slashed(s), set()
    if not s: return found
    for t in (re.sub(r"^(?:\.{1,2}/)+", "", s), posixpath.normpath(posixpath.join(posixpath.dirname(base), s))):
        t = t.strip("/")
        if t in tracked: found.add(t)
        elif t in dirs: found.add(t + "/a-file-of-this-directory")
    return found
def spelled(s):
    found = set()
    for token in re.findall(r"(?:engine|ui|scripts|updater|installer)/[\w./-]*|engine-manifest\.json", slashed(s)):
        token = token.rstrip("./")
        if token in tracked: found.add(token)
        elif token in dirs: found.add(token + "/a-file-of-this-directory")
    return found
LITERAL = r"""(?:"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*')"""
JOINED = re.compile(LITERAL + r"(?:[\s)]*[,/][\s(]*" + LITERAL + r")+")
JOINS = re.compile(r"\b(?:Join|join|resolve|relative|Path|PurePath|PurePosixPath|PureWindowsPath|URL)\s*\(|\bJoin-Path\b")
DYNAMIC_MODULES = {"importlib", "runpy", "imp", "pkgutil", "zipimport"}
DYNAMIC_NAMES = {"__import__", "exec", "eval", "execfile"}
def arguments(body, start):
    if body[start - 1] != "(":
        end = body.find("\n", start)
        return body[start:end if end >= 0 else len(body)]
    depth, i = 1, start
    while i < len(body) and depth:
        depth += {"(": 1, ")": -1}.get(body[i], 0); i += 1
    return body[start:i - 1]
by_suffix = {}
for path in tracked:
    if path.endswith(".py"):
        parts = path.split("/")
        for i in range(len(parts)): by_suffix.setdefault("/".join(parts[i:]), set()).add(path)
def modules(path, body):
    try: tree = ast.parse(body)
    except SyntaxError as error: sys.exit(f"{path} cannot be parsed, so what it imports cannot be told: {error}")
    names = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import): names |= {a.name for a in node.names}
        elif isinstance(node, ast.ImportFrom):
            names.add(node.module or ""); names |= {f"{node.module or ''}.{a.name}".strip(".") for a in node.names}
        used = getattr(node, "id", None) or getattr(node, "attr", None)
        if isinstance(node, ast.ImportFrom): used = next((a.name for a in node.names if a.name in DYNAMIC_NAMES), None)
        elif isinstance(node, ast.Attribute) and used != "__import__": used = used if getattr(node.value, "id", "") in ("builtins", "__builtins__") else None
        if used in DYNAMIC_NAMES: sys.exit(f"{path} uses {used}, which imports or runs code by a computed name")
    if DYNAMIC_MODULES & {name.split(".")[0] for name in names}:
        sys.exit(f"{path} imports import machinery, which imports by a computed name this scan cannot follow")
    found = set()
    for name in filter(None, names):
        for sfx in (name.replace(".", "/") + ".py", name.replace(".", "/") + "/__init__.py"): found.update(by_suffix.get(sfx, ()))
    return found
def named(path):
    body = text(path)
    if path == "ui/scripts/build-mac-remote.sh": body = re.sub(r"(?<!\S)-Iengine/overlay(?:/chrome/browser/ui/zan)?(?=\s|$)", "", body)
    if path in ("ui/packages/zan_shell/pion.toml", "ui/scripts/build-win-remote.py"): body = re.sub(r'"-I\.\./\.\./\.\./engine/overlay(?:/chrome/browser/ui/zan)?"', '""', body)
    if path == "ui/scripts/cpp_host_harness.py": body = re.sub(r'^OVERLAY_DIR = REPO_ROOT / "engine/overlay"$', "", body, flags=re.M)
    found, lits = spelled(body), lambda s: [m[1:-1] for m in re.findall(LITERAL, s)]
    for run in JOINED.finditer(body):
        joined = "/".join(lits(run.group(0))); found |= spelled(joined) | known(joined, path)
    for join in JOINS.finditer(body):
        for piece in lits(arguments(body, join.end())): found |= known(piece, path)
    for lit in lits(body):
        if lit.startswith(("./", "../", ".\\", "..\\")): found |= known(lit, path)
    return found | (modules(path, body) if path.endswith(".py") else set())
def reach(roots, unread=()):
    seen, todo = set(), set(roots)
    while todo:
        path = todo.pop()
        if path not in seen:
            seen.add(path)
            if path in tracked and not path.endswith(".md"):
                left = tuple(tree for by, tree in unread if by == path)
                todo |= {n for n in named(path) if not n.startswith(left)} - seen
    return seen
engine_by_name = {}
for p in tracked:
    if p.startswith("engine/"): engine_by_name.setdefault(posixpath.basename(p), set()).add(p)
def engine_includes(path):
    found = set()
    for rest in re.findall(r"(?m)^[ \t]*#[ \t]*(?:include|include_next|import)\b[ \t]*(.*)$", text(path)):
        match = re.match(r'"([^"]+)"|<([^>]+)>', rest)
        if not match: sys.exit(f"{path} includes `{rest.strip()}`, a name this scan cannot read")
        found |= engine_by_name.get(posixpath.basename(slashed(match.group(1) or match.group(2))), set())
    return found
native = [p for p in tracked if p.endswith((".c", ".h", ".m", ".mm", ".cc", ".cpp", ".hpp")) and (p.startswith(("ui/packages/", "ui/native/")) or (posixpath.dirname(p) == "ui/scripts" and "_test." not in p))]
included, todo = set(), set().union(*map(engine_includes, native))
while todo:
    h = todo.pop()
    if h not in included: included.add(h); todo |= engine_includes(h) - included
DISPATCH_ONLY_SYNC_E2E = frozenset((
    "ui/scripts/real_browser/multi_profile_sync_e2e.py",
    "ui/scripts/real_browser/pin_sync_two_profiles.py",
    "ui/scripts/real_browser/sync_five_scopes_e2e.py",
))
def is_real_browser_offline_only(p):
    if p in DISPATCH_ONLY_SYNC_E2E:
        return True
    if p.startswith("ui/scripts/real_browser/") and p.endswith("_test.py"):
        return "/" not in p[len("ui/scripts/real_browser/"):]
    return False
real_browser_offline_only = {p for p in tracked if is_real_browser_offline_only(p)}
for p in sorted(real_browser_offline_only):
    modules(p, text(p))
browser_roots = {
    p for p in tracked
    if p.startswith(("ui/scripts/real_browser/", ".github/actions/real-browser/"))
    and p not in real_browser_offline_only
}
own = ("updater/", "installer/", "scripts/release/")
updater_win_roots = {p for p in tracked if p.startswith("updater/") and p.endswith((".pion", "/pion.toml"))} | {"scripts/release/test-win-machine-installer.ps1"}
SYNC, _SYNC_BOOL_FLAGS, _SYNC_VALUE_FLAGS, _BAD_SHELL_CHARS = "engine/scripts/sync-engine.mjs", frozenset(("--no-delta",)), frozenset(("--manifest", "--engine-dir", "--platform")), set("`,[]()")
def _is_safe_sync_value(val, raw_val):
    if not val or not raw_val or val.startswith("-") or raw_val.lstrip("\"'").startswith("-"): return False
    if "$(" in raw_val or "${" in raw_val or "`" in raw_val or any(ch in raw_val for ch in ",[]()\\"): return False
    return "$" not in raw_val or (raw_val[0] in "\"'" and raw_val[-1] == raw_val[0])
def _is_clean_non_dev_sync(line, runs, words, arguments):
    if len(runs) != 1 or line.rstrip().endswith("\\"): return False
    sw = words[runs[0]]
    if not sw.endswith("sync-engine.mjs") or any(ch in sw for ch in ",[]()=$"): return False
    try:
        rl = shlex.shlex(line, posix=False, punctuation_chars=True); rl.whitespace_split = True; rw = list(rl)
    except ValueError: return False
    if len(rw) != len(words) or runs[0] == 0 or rw[runs[0] - 1] != "node": return False
    if any(ch in rw[runs[0]] for ch in "$=") or any("<" in w or ">" in w for w in rw[runs[0]:]): return False
    ra, i = rw[runs[0] + 1 : runs[0] + 1 + len(arguments)], 0
    while i < len(arguments):
        tok, raw_tok = arguments[i], ra[i]
        if "$(" in raw_tok or any(ch in raw_tok for ch in _BAD_SHELL_CHARS) or raw_tok == "\\": return False
        if tok in _SYNC_BOOL_FLAGS:
            if "$" in raw_tok: return False
            i += 1
        elif tok in _SYNC_VALUE_FLAGS:
            if "$" in raw_tok or i + 1 >= len(arguments) or not _is_safe_sync_value(arguments[i + 1], ra[i + 1]): return False
            i += 2
        elif "=" in tok and "=" in raw_tok:
            flag, val = tok.split("=", 1); rf, rv = raw_tok.split("=", 1)
            if flag not in _SYNC_VALUE_FLAGS or "$" in rf: return False
            if raw_tok[0] in "\"'" and raw_tok[-1] == raw_tok[0] and not rv.startswith(raw_tok[0]): rv = raw_tok[0] + rv
            if not _is_safe_sync_value(val, rv): return False
            i += 1
        else: return False
    return True
def sync_line(lines, line_idx, rel_path):
    line = lines[line_idx]
    if rel_path.endswith((".yml", ".yaml")):
        ci = len(line) - len(line.lstrip(" "))
        for j in range(line_idx - 1, -1, -1):
            if not lines[j].strip(): continue
            if len(lines[j]) - len(lines[j].lstrip(" ")) < ci:
                if lines[j].rstrip().endswith((">", ">-", ">+")): return (False, False)
                break
    try:
        w = shlex.shlex(line, posix=True, punctuation_chars=True); w.whitespace_split = True; words = list(w)
    except ValueError: return (False, False)
    runs = [i for i, word in enumerate(words) if "sync-engine.mjs" in word]
    if not runs: return None
    args = words[runs[0] + 1:]
    for i, word in enumerate(args):
        if word and not word.strip(";&|()<>"): args = args[:i]; break
    return (len(runs) == 1 and "--no-delta" in args, _is_clean_non_dev_sync(line, runs, words, args))
syncs = [said for p in reach(browser_roots, [(SYNC, "")]) if p in tracked and p != SYNC and not p.endswith(".md")
         for fl in [text(p).splitlines()] for idx, line in enumerate(fl) if "sync-engine.mjs" in line
         for said in [sync_line(fl, idx, p)] if said is not None]
unread_sync = ([((SYNC, "updater/"))] if syncs and all(nd for nd, _ in syncs) else []) + (
    [(SYNC, "engine/scripts/engine-build-id.mjs"), (SYNC, "engine/scripts/ensure-mac-host.mjs")] if syncs and all(nv for _, nv in syncs) else [])
held = (
    {("browser", p) for p in included | reach(browser_roots, unread_sync)}
    | {("ui_offline", p) for p in real_browser_offline_only}
    | {("updater_win", p) for p in reach(updater_win_roots) if not p.startswith(own)}
)
if "--repository" in sys.argv[2:]:
    for must in ("engine/overlay/chrome/browser/ui/zan/zan_remote_api.h", "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h",
                 "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h", "engine/VERSION", "engine-manifest.json",
                 "engine/scripts/sync-engine.mjs", "engine/scripts/e2e-real-engine.mjs", "scripts/release/native-host-check.mjs"):
        if ("browser", must) not in held: sys.exit(f"held_scan no longer finds {must}")
    if "scripts/release/package-win-sfx.mjs" not in reach(updater_win_roots): sys.exit("held_scan no longer finds package-win-sfx.mjs")
for key, path in sorted(held):
    if not path.endswith(".md"): print(f"{key}\t{path}")
PY
python3 "${WORK}/held_scan.py" "${ROOT}" --repository > "${WORK}/held.txt"
while IFS=$'\t' read -r HELD_KEY HELD_PATH; do
  HEAD="$(commit_paths "${HELD_PATH}")"
  HELD_OUT="$(EVENT_NAME=pull_request PR_BASE_SHA="${BASE_SHA}" PUSH_BEFORE_SHA="" HEAD_SHA="${HEAD}" REPO_DIR="${REPO}" \
    GITHUB_OUTPUT="" bash "${SCRIPT}" 2>/dev/null)"
  [[ $'\n'"$HELD_OUT"$'\n' == *$'\n'"${HELD_KEY}=true"$'\n'* ]] \
    || fail "${HELD_PATH} is read by ${HELD_KEY}, but changing it alone leaves ${HELD_KEY} off: ${HELD_OUT}"
  PASS_COUNT=$((PASS_COUNT + 1))
done < "${WORK}/held.txt"

# Section 14: held_scan.py positive fixture + routing-changing counterexamples
SCAN="${WORK}/scan"
mkdir -p "${SCAN}"
git -C "${SCAN}" init -q
scan_file() { local rel="$1"; shift; mkdir -p "${SCAN}/$(dirname -- "${rel}")"; printf '%s\n' "$@" > "${SCAN}/${rel}"; git -C "${SCAN}" add -- "${rel}"; }
ZAN_DIR=engine/overlay/chrome/browser/ui/zan
for REL in engine/VERSION engine-manifest.json "${ZAN_DIR}/zan_invar_abi.h" "${ZAN_DIR}/zan_angle.h" "${ZAN_DIR}/zan_inner.h" \
  "${ZAN_DIR}/zan_unused.h" "${ZAN_DIR}/zan_pieces.cc" engine/scripts/apply-patches.mjs engine/scripts/engine-build-id.mjs \
  engine/scripts/ensure-mac-host.mjs engine/scripts/tool.mjs engine/gn/win.gn ui/deps.env ui/scripts/by_name_test.py \
  ui/scripts/pkg/__init__.py ui/scripts/unread_test.py scripts/release/package-win-sfx.mjs updater/pion/pion.toml; do
  scan_file "${REL}" "fixture"
done
scan_file "${ZAN_DIR}/zan_quoted.h" '#include "zan_inner.h"'
scan_file ui/packages/zan_shell/src/zan_invar_bridge.c '#include <zan_angle.h>' '#  include "zan_quoted.h"' '#import "zan_invar_abi.h"' '#include <stdint.h>'
scan_file ui/scripts/real_browser/userdata.py 'import os, by_name_test as by_name' 'from pkg import anything' 'from pathlib import Path' \
  'PIECES = Path("engine") / "overlay" / "chrome" / "browser" / "ui" / "zan" / "zan_pieces.cc"' \
  'def under(name): return os.path.join(os.getcwd(), "engine", "gn", name)' \
  '# importlib, __import__ and exec() in comments/strings import nothing' \
  'NOTE = "importlib.import_module(unread_test) or eval(x)"'
scan_file engine/scripts/e2e-real-engine.mjs 'import "./apply-patches.mjs";' 'const v = path.resolve(SCRIPT_DIR, "..", "VERSION");'
scan_file engine/scripts/sync-engine.mjs 'const p = path.join(rootDir, "updater", "pion");' 'await import("./engine-build-id.mjs");' 'const h = "node engine/scripts/ensure-mac-host.mjs";'
ACTION_LINE='run: node engine/scripts/e2e-real-engine.mjs && node engine/scripts/tool.mjs'
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" 'run: node engine/scripts/sync-engine.mjs --platform "$platform" --no-delta'
scan_file updater/pion/src/paths_test.pion 'let v = path_join("..", "..", "..", "engine", "VERSION")' 'let own = path_join("..", "..", "..", "scripts", "release", "package-win-sfx.mjs")'
scan_file scripts/release/test-win-machine-installer.ps1 '$manifest = Join-Path $repoRoot "engine-manifest.json"'
python3 "${WORK}/held_scan.py" "${SCAN}" > "${WORK}/scanned.txt"
SCAN_WANT="$(printf '%s\n' \
  "browser .github/actions/real-browser/action.yml" "browser engine/VERSION" "browser engine/a-file-of-this-directory" \
  "browser engine/gn/a-file-of-this-directory" "browser ${ZAN_DIR}/zan_angle.h" "browser ${ZAN_DIR}/zan_inner.h" \
  "browser ${ZAN_DIR}/zan_invar_abi.h" "browser ${ZAN_DIR}/zan_pieces.cc" "browser ${ZAN_DIR}/zan_quoted.h" \
  "browser engine/scripts/apply-patches.mjs" "browser engine/scripts/e2e-real-engine.mjs" "browser engine/scripts/sync-engine.mjs" \
  "browser engine/scripts/tool.mjs" "browser ui/scripts/by_name_test.py" "browser ui/scripts/pkg/__init__.py" \
  "browser ui/scripts/real_browser/userdata.py" "updater_win engine-manifest.json" "updater_win engine/VERSION")"
[[ "$(tr '\t' ' ' < "${WORK}/scanned.txt" | LC_ALL=C sort)" == "$(LC_ALL=C sort <<< "${SCAN_WANT}")" ]] \
  || fail "held_scan fixture mismatch:
$(cat "${WORK}/scanned.txt")"
PASS_COUNT=$((PASS_COUNT + 1))

scan_stops() {
  local text="$1" rel="$2" out rc=0; shift
  scan_file "$@"
  out="$(python3 "${WORK}/held_scan.py" "${SCAN}" 2>&1 >/dev/null)" || rc=$?
  git -C "${SCAN}" rm -q -f -- "${rel}"
  [[ "${rc}" -ne 0 && "${out}" == *"${text}"* ]] || fail "scan must stop on ${rel} with '${text}' (rc=${rc}, out=${out})"
  PASS_COUNT=$((PASS_COUNT + 1))
}
scan_stops "a name this scan cannot read" ui/packages/zan_shell/src/computed.c '#include ZAN_HEADER_NAME'
scan_stops "cannot be parsed" ui/scripts/real_browser/broken.py 'def broken(:'
scan_stops "cannot be parsed" ui/scripts/real_browser/multi_profile_sync_e2e.py 'def broken(:'
scan_stops "by a computed name" ui/scripts/real_browser/foo_test.py 'import importlib' 'importlib.import_module("by_name" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/dynamic.py 'import importlib' 'importlib.import_module("by_name" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/dunder.py 'unread = __import__("unread" + "_test")'
scan_stops "by a computed name" ui/scripts/real_browser/executed.py 'import builtins' 'builtins.exec("import unread_test")'

scan_check_sync() { # <want_updater:yes|no> <want_dev:yes|no> <label>
  local out u=no d=no
  out="$(python3 "${WORK}/held_scan.py" "${SCAN}")"
  grep -qx $'browser\tupdater/a-file-of-this-directory' <<< "${out}" && u=yes
  grep -qx $'browser\tengine/scripts/engine-build-id.mjs' <<< "${out}" && grep -qx $'browser\tengine/scripts/ensure-mac-host.mjs' <<< "${out}" && d=yes
  [[ "${u}" == "$1" && "${d}" == "$2" ]] || fail "sync scan ($3): got updater=${u} dev=${d}, want $1 $2"
  PASS_COUNT=$((PASS_COUNT + 1))
}
scan_check_sync no no "action syncing with --no-delta"
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" 'run: bash ui/scripts/sync-browser-engine.sh "$platform"'
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1"'
scan_check_sync yes no "helper without --no-delta"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta # --dev'
scan_check_sync no no "helper with --no-delta and --dev only in comment"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" # --no-delta'
scan_check_sync yes no "--no-delta only in comment"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta --dev'
scan_check_sync no yes "explicit --dev flag"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta $SYNC_ARGS'
scan_check_sync no yes "unquoted var expansion"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta \' '  --dev'
scan_check_sync yes yes "multiline backslash continuation"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "${EXTRA:---dev}" --no-delta'
scan_check_sync no yes "brace parameter expansion"
scan_file ui/scripts/sync-browser-engine.sh 'node engine/scripts/sync-engine.mjs --platform "$1" --no-delta'
scan_file ui/scripts/real_browser/resync_dev.py 'import subprocess' 'subprocess.run(["node", "engine/scripts/sync-engine.mjs", "--no-delta"])'
scan_check_sync yes yes "Python subprocess fail-closed"
git -C "${SCAN}" rm -q -f -- ui/scripts/real_browser/resync_dev.py ui/scripts/sync-browser-engine.sh
scan_file .github/actions/real-browser/action.yml "${ACTION_LINE}" 'run: >' '  node engine/scripts/sync-engine.mjs --platform "$1" --no-delta' '  --dev'
scan_check_sync yes yes "YAML folded block scalar hiding --dev"
}

part_queue_cold() { # sections 15-16: merge_group base selection and patch_cold
HEAD="$(commit_paths docs/queued.md)"
assert_case "merge-group-docs-only" merge_group "${BASE_SHA}" "" "${HEAD}" false false false false
HEAD="$(commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "merge-group-ui" merge_group "${BASE_SHA}" "" "${HEAD}" false false true true
HEAD="$(commit_paths updater/pion/src/update_command.pion)"
SECOND_PR="$(PARENT="${HEAD}" commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "merge-group-two-prs-add-up" merge_group "${BASE_SHA}" "" "${SECOND_PR}" true true true true false false true
assert_case "merge-group-empty-base" merge_group "" "" "${HEAD}" true true true true true true true true true true true true true true true
assert_case "merge-group-unreachable-base" merge_group "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "" "${HEAD}" true true true true true true true true true true true true true true true
HEAD="$(commit_paths docs/queued.md)"
OUT_FILE="${WORK}/out.${PART}.txt"
: > "${OUT_FILE}"
EVENT_NAME=merge_group PR_BASE_SHA="${BASE_SHA}" PUSH_BEFORE_SHA="${BASE_SHA}" MERGE_GROUP_BASE_SHA="" HEAD_SHA="${HEAD}" \
  REPO_DIR="${REPO}" GITHUB_OUTPUT="${OUT_FILE}" bash "${SCRIPT}" 2>/dev/null
grep -qx 'ui_mac=true' "${OUT_FILE}" && grep -qx 'ui_offline=true' "${OUT_FILE}" && grep -qx 'ui_win=true' "${OUT_FILE}" \
  || fail "merge_group read a base other than MERGE_GROUP_BASE_SHA: $(cat "${OUT_FILE}")"
PASS_COUNT=$((PASS_COUNT + 1))

assert_cold() { # <name> <event> <base> <head> <want>
  local out_file="${WORK}/out.${PART}.txt" push_before="" base="$3" output
  if [[ "$2" == "push" ]]; then push_before="$3"; base=""; fi
  run_classifier "$2" "${base}" "${push_before}" "$4" "${out_file}"
  output="$(<"$out_file")"
  [[ $'\n'"$output"$'\n' == *$'\n'"patch_cold=$5"$'\n'* ]] || fail "$1: want patch_cold=$5, got: $output"
  PASS_COUNT=$((PASS_COUNT + 1))
}
for ON in engine/scripts/verify-child-probe-binding.mjs engine/scripts/new-check.mjs engine/scripts/patch-manifest.mjs \
  engine/patches/manifest.json engine/patches/0001-zan.patch engine/overlay/chrome/browser/ui/zan/zan_heartbeat.cc \
  engine/overlay/chrome/browser/ui/zan/win_notes.md engine/overlay/chrome/app/theme/chromium/win/chromium.ico \
  engine-manifest.json unknown-root-config.toml .github/workflows/ci.yml .github/workflows/browser-desktops.yml \
  .github/scripts/browser_desktops.py .github/actions/new-browser-action/action.yml; do
  assert_cold "patch-cold-on-${ON}" pull_request "${BASE_SHA}" "$(commit_paths "${ON}")" true
done
HEAD="$(commit_paths engine/patches/0004-sidebar-and-frame.patch)"
assert_cold "patch-cold-merge-group" merge_group "${BASE_SHA}" "${HEAD}" true
assert_cold "patch-cold-push" push "${BASE_SHA}" "${HEAD}" true
for OFF in docs/architecture.md mobile/packages/mobile_core/src/omnibox.pion ui/packages/zan_shell/src/sidebar.pion ui/packages/shell_ui/shell_style.pion \
  engine/VERSION updater/pion/src/update_command.pion ui/scripts/probe_test.py ui/deps.env .github/scripts/integration-required.py; do
  assert_cold "patch-cold-off-${OFF}" pull_request "${BASE_SHA}" "$(commit_paths "${OFF}")" false
done
HEAD="$(commit_paths docs/only.md)"
for ev in push schedule workflow_dispatch merge_group; do
  assert_cold "patch-cold-fallback-${ev}" "${ev}" "" "${HEAD}" true
done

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
    sys.exit("patch-manifest.mjs scan no longer finds verify-child-probe-binding.mjs")
for p in sorted(held):
    if not os.path.isfile(os.path.join(root, p)):
        sys.exit(f"{p} does not exist")
    print(p)
PY
while IFS= read -r HELD_PATH; do
  assert_cold "patch-cold-held-${HELD_PATH}" pull_request "${BASE_SHA}" "$(commit_paths "${HELD_PATH}")" true
done < "${WORK}/cold-held.txt"
}

part_workflows() { # unified ci.yml / pr-redlines.yml / ci-policy.yml invariants + Integration Required + base selection
python3 - "${ROOT}" "${JUDGE}" <<'PY'
import json, re, runpy, subprocess, sys
root, judge = sys.argv[1], sys.argv[2]
def read(rel): return open(f"{root}/{rel}", encoding="utf-8").read()

for wf in ("ci.yml", "pr-redlines.yml", "ci-policy.yml"):
    m_on = re.search(r"(?ms)^on:\n(?P<body>.*?)(?=^\S)", read(f".github/workflows/{wf}"))
    if not m_on or not re.search(r"(?m)^  merge_group:\n    types: \[checks_requested\]\n", m_on["body"]) \
            or not re.search(r"(?m)^  pull_request:", m_on["body"]) or not re.search(r"(?m)^  push:\n    branches: \[main\]", m_on["body"]):
        sys.exit(f"{wf} trigger mismatch")
text, redlines = read(".github/workflows/ci.yml"), read(".github/workflows/pr-redlines.yml")
m_pr = re.search(r"(?m)^  pull_request:\n(?P<body>(?:    .*\n)+)", text)
m_push = re.search(r"(?m)^  push:\n(?P<body>(?:    .*\n)+)", text)
m_types = re.search(r"(?m)^    types:\s*\[([^\]]+)\]", m_pr["body"]) if m_pr else None
types = {t.strip() for t in m_types.group(1).split(",") if t.strip()} if m_types else set()
if not m_pr or not m_push or re.search(r"(?m)^    paths(?:-ignore)?:", m_pr["body"] + m_push["body"]):
    sys.exit("ci.yml must not define paths/paths-ignore on pull_request/push")
if "ready_for_review" in types or not {"opened", "synchronize", "reopened"} <= types:
    sys.exit(f"ci.yml pull_request.types invalid: {sorted(types)}")
if "  workflow_dispatch:\n" not in text or "  schedule:\n    - cron: '17 */4 * * *'\n    - cron: '47 */4 * * *'\n" not in text:
    sys.exit("ci.yml missing workflow_dispatch or four-hour schedules")
if re.search(r"setup-go|\bgo (?:build|test|vet|run)\b", text): sys.exit("ci.yml must not use Go")
def check_cache_saves(name, src):
    if re.search(r"actions/cache@v", src):
        return f"{name} must not use actions/cache@v"
    lines = src.splitlines()
    for idx, line in enumerate(lines):
        m = re.match(r"^( +)(?:-\s+)?uses:\s*actions/cache/save@", line)
        if not m:
            continue
        indent = len(m.group(1))
        start = idx
        if not line.lstrip().startswith("- "):
            for j in range(idx - 1, -1, -1):
                if re.match(rf"^ {{{max(0, indent - 2)}}}-\s+", lines[j]):
                    start = j
                    break
        end = len(lines)
        for j in range(idx + 1, len(lines)):
            if re.match(rf"^ {{{max(0, indent - 2)}}}-\s+", lines[j]) or (lines[j].strip() and len(lines[j]) - len(lines[j].lstrip()) < max(0, indent - 2)):
                end = j
                break
        step_block = "\n".join(lines[start:end])
        if_m = re.search(r"(?m)^ +if:\s*(.+)$", step_block)
        if not if_m:
            return f"{name} cache save step at line {idx + 1} has no if: guard"
        if "github.ref == 'refs/heads/main'" not in if_m.group(1):
            return f"{name} cache save not gated on main: {if_m.group(1)}"
    return None

if not check_cache_saves("synthetic-unconditional", "    steps:\n      - name: Save\n        uses: actions/cache/save@v4\n"):
    sys.exit("check_cache_saves failed to reject unconditional actions/cache/save@v4")

for name, src in (
    ("ci.yml", text),
    ("pr-redlines.yml", redlines),
    ("setup-win-pion", read(".github/actions/setup-win-pion/action.yml")),
    ("setup-macos-pion", read(".github/actions/setup-macos-pion/action.yml")),
    ("setup-invar-deps", read(".github/actions/setup-invar-deps/action.yml")),
):
    err = check_cache_saves(name, src)
    if err:
        sys.exit(err)
jobs = {m.group(1): m.group("body") for m in re.finditer(
    r"(?m)^  ([a-zA-Z0-9_-]+):\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text.split("\njobs:\n", 1)[1])}
for need in ("changes", "patch-cold-check", "integration-required", "prune-caches"):
    if need not in jobs: sys.exit(f"ci.yml missing job {need}")
changes, ir = jobs["changes"], jobs["integration-required"]
if not (0 <= changes.find("run: bash .github/scripts/test-classify-ci-changes.sh\n") < changes.find("run: bash .github/scripts/classify-ci-changes.sh\n")) \
        or "github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'" not in changes \
        or "actions: read" not in changes or "GH_TOKEN:" not in changes:
    sys.exit("ci.yml changes job missing self-test order, schedule/dispatch gate, actions: read or GH_TOKEN")
for line in ("      updater_mac: ${{ steps.filter.outputs.updater_mac }}\n",
             "      ui_mac: ${{ steps.filter.outputs.ui_mac }}\n",
             "      ui_offline: ${{ steps.filter.outputs.ui_offline }}\n",
             "      ui_win: ${{ steps.filter.outputs.ui_win }}\n",
             "      ui_win_pr: ${{ steps.filter.outputs.ui_win_pr }}\n",
             "      only_job: ${{ steps.only_job.outputs.only_job }}\n",
             "      patch_cold: ${{ steps.filter.outputs.patch_cold }}\n",
             "      mobile: ${{ steps.filter.outputs.mobile }}\n",
             "      leak_long: ${{ steps.filter.outputs.leak_long }}\n",
             "          SCHEDULE_CRON: ${{ github.event.schedule }}\n",
             "          MERGE_GROUP_BASE_SHA: ${{ github.event.merge_group.base_sha }}\n",
             "          HEAD_SHA: ${{ github.event.merge_group.head_sha || github.sha }}\n"):
    if line not in changes: sys.exit(f"ci.yml changes missing {line.strip()!r}")
if "          ZAN_LEAK_LONG: ${{ needs.changes.outputs.leak_long == 'true' && '1' || '0' }}\n" not in jobs["native-ui"]:
    sys.exit("ci.yml native-ui must pass ZAN_LEAK_LONG from needs.changes.outputs.leak_long")
cold = jobs["patch-cold-check"]
if "        run: node engine/scripts/patch-manifest.mjs cold-check\n" not in cold or "continue-on-error" in cold:
    sys.exit("ci.yml patch-cold-check must run patch-manifest.mjs cold-check without continue-on-error")
if "    name: Integration Required\n" not in ir or "    if: always()\n" not in ir or "continue-on-error" in ir \
        or "python3 -I -B .github/scripts/integration-required.py" not in ir:
    sys.exit("ci.yml integration-required misconfigured")
for line in ("          NEEDS_JSON: ${{ toJSON(needs) }}\n", "          EVENT_NAME: ${{ github.event_name }}\n",
             "          PR_DRAFT: ${{ github.event.pull_request.draft }}\n", "          SCHEDULE_CRON: ${{ github.event.schedule }}\n"):
    if line not in ir: sys.exit(f"ci.yml integration-required missing {line.strip()!r}")
m_needs = re.search(r"(?m)^    needs: \[([^\]]*)\]$", ir)
needs = {n.strip() for n in m_needs.group(1).split(",")} if m_needs else set()
others = set(jobs) - {"integration-required", "prune-caches", "seed-browser-pip-win"}
if needs != others: sys.exit(f"integration-required needs {sorted(needs)} != {sorted(others)}")
spec = json.loads(subprocess.check_output([sys.executable, judge, "--spec"], text=True))
if set(spec) != others - {"changes"}: sys.exit(f"integration-required.py --spec {sorted(spec)} != {sorted(others - {'changes'})}")
for job, expr in spec.items():
    m_if = re.search(r"(?m)^    if: (.+)$", jobs[job])
    if not m_if or m_if.group(1).strip() != expr: sys.exit(f"ci.yml {job} if: != --spec {expr!r}")
    needs_line = {"browser-mac": "[changes, native-ui]", "browser-win": "[changes, native-ui-win]"}.get(job, "changes")
    if f"    needs: {needs_line}\n" not in jobs[job]: sys.exit(f"ci.yml {job} must need {needs_line}")
if set(re.findall(r"(?m)^      ([a-z_]+): \$\{\{ steps\.filter\.outputs\.\1 \}\}$", changes)) != set(runpy.run_path(judge)["OUTPUTS"]):
    sys.exit("changes outputs != integration-required.py OUTPUTS")

# Evaluate key job if: expressions directly against event/flag truth tables
def eval_gh_if(expr_str, ui=False, ui_mac=None, ui_offline=None, ui_win=None, ev="pull_request", win_pr=False, mac_pr=False, sfx=False, sfx_pr=False, only_job=""):
    py = expr_str
    for k, v in (
        ("ui_mac", ui if ui_mac is None else ui_mac),
        ("ui_offline", ui if ui_offline is None else ui_offline),
        ("ui_win", ui if ui_win is None else ui_win),
        ("ui", ui),
        ("ui_win_pr", win_pr),
        ("ui_mac_pr", mac_pr),
        ("updater_win_sfx", sfx),
        ("updater_win_sfx_pr", sfx_pr),
    ):
        py = py.replace(f"needs.changes.outputs.{k} == 'true'", str(v))
    for e in ("pull_request", "schedule", "workflow_dispatch"):
        py = py.replace(f"github.event_name != '{e}'", str(ev != e))
    py = py.replace("needs.changes.outputs.only_job == ''", str(only_job == ""))
    py = re.sub(r"needs\.changes\.outputs\.only_job == '([^']+)'", lambda m: str(only_job == m.group(1)), py)
    py = py.replace("&&", " and ").replace("||", " or ")
    if any(tok in py for tok in ("needs.", "github.")):
        sys.exit(f"unparsed token in if: {expr_str!r}")
    return bool(eval(py, {"__builtins__": {}}, {}))

for job, args, want in (
    ("native-ui", dict(ui=True, ev="pull_request"), False), ("native-ui", dict(ui=True, ev="pull_request", mac_pr=True), True),
    ("native-ui", dict(ui=True, ev="merge_group"), True), ("native-ui", dict(ui=False, ev="push"), False),
    ("native-ui", dict(ui_offline=True, ui_mac=False, ui_win=False, ev="merge_group"), False),
    ("native-ui-offline", dict(ui=True, ev="pull_request"), True),
    ("native-ui-offline", dict(ui_offline=True, ui_mac=False, ui_win=False, ev="merge_group"), True),
    ("native-ui-win", dict(ui=True, ev="pull_request", win_pr=False), False), ("native-ui-win", dict(ui=True, ev="pull_request", win_pr=True), True),
    ("native-ui-win", dict(ui_offline=True, ui_mac=False, ui_win=False, ev="merge_group"), False),
    ("native-ui-win", dict(ui=True, ev="workflow_dispatch", only_job="browser-win"), True), ("native-ui-win", dict(ui=True, ev="workflow_dispatch", only_job="updater-win-sfx"), False),
    ("updater-win-sfx", dict(sfx=True, ev="pull_request", sfx_pr=False), False), ("updater-win-sfx", dict(sfx=True, ev="pull_request", sfx_pr=True), True),
    ("updater-win-sfx", dict(sfx=True, ev="schedule", sfx_pr=True), False), ("updater-win-sfx", dict(sfx=True, ev="merge_group"), True),
):
    if eval_gh_if(spec[job], **args) != want: sys.exit(f"{job} if: truth-table mismatch for {args}")
reuse = runpy.run_path(f"{root}/.github/scripts/main-ci-reuse.py")
writers = {re.search(r"(?m)^    name: (.+)$", body)[1] for j, body in jobs.items() if j not in ("changes", "seed-browser-pip-win") and "actions/cache/save@" in body}
if reuse["GROUP_PATHS"].keys() != reuse["GROUP_WRITERS"].keys() or writers != set().union(*reuse["GROUP_WRITERS"].values()) \
        or not text.startswith("name: " + reuse["WORKFLOW"] + "\n") or set(reuse["GROUP_COOLDOWNS"]) != {"ui_offline", "ui_win", "ui_mac"}:
    sys.exit("main-ci-reuse.py out of sync with ci.yml")
reach_inputs = {p for call in re.findall(r"REACH_HASH: \$\{\{ hashFiles\(([^)]+)\) \}\}", changes) for p in re.findall(r"'([^']+)'", call)}
for ui_group in ("ui_mac", "ui_win"):
    if not reach_inputs <= (set(reuse["INPUTS"]) | set(reuse["GROUP_PUSH_INPUTS"].get(ui_group, ()))):
        sys.exit(f"main-ci-reuse.py {ui_group} missing reach cache inputs")
for j in ("updater-win", "win-installer-smoke", "native-ui", "native-ui-win", "patch-cold-check", "mobile"):
    if "actions: write" in jobs[j]: sys.exit(f"ci.yml {j} must not request actions: write")
PY
PASS_COUNT=$((PASS_COUNT + 1))

# Extract & run ci.yml pip-seed-check and only_job steps + pr-redlines.yml base selection
extract_step() { # <workflow> <step-name-regex> <out-script>
  python3 - "$1" "$2" > "$3" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
m = re.search(rf"(?m)^      - name: {sys.argv[2]}\n(?:        (?!run:).*\n)*        run: \|\n(?P<body>(?:          .*\n|\n)+)", text)
if not m:
    sys.exit(f"step matching {sys.argv[2]!r} not found in {sys.argv[1]}")
print("".join(line[10:] if line.strip() else "\n" for line in m.group("body").splitlines(True)), end="")
PY
}
extract_step "${CI_YML}" "Check Windows browser pip site-packages cache" "${WORK}/pip-seed-check.sh"
extract_step "${CI_YML}" "Resolve workflow_dispatch only_job input" "${WORK}/soak-run.sh"
extract_step "${ROOT}/.github/workflows/pr-redlines.yml" "Enforce [^\n]*" "${WORK}/redlines-run.sh"

gh() { case "${mode}" in zero) echo 0 ;; one) echo 1 ;; fail) return 1 ;; bad) echo nope ;; *) return 99 ;; esac; }
export -f gh
for row in "pr-skip|pull_request|refs/pull/1/merge|tok|never|false" "mg-skip|merge_group|refs/heads/gh-readonly-queue/main/pr-1|tok|never|false" \
  "branch-skip|push|refs/heads/feat|tok|never|false" "empty-token|push|refs/heads/main||never|false" \
  "cache-hit|push|refs/heads/main|tok|one|false" "cache-miss|push|refs/heads/main|tok|zero|true" \
  "api-fail-open|push|refs/heads/main|tok|fail|false" "api-bad-open|push|refs/heads/main|tok|bad|false"; do
  IFS='|' read -r label ev ref tok mode want <<< "${row}"
  : > "${WORK}/pip-seed.out"
  EVENT_NAME="${ev}" REF_NAME="${ref}" GH_TOKEN="${tok}" REQ_HASH="abc123" GITHUB_REPOSITORY="AFK-surf/zan" \
    GITHUB_OUTPUT="${WORK}/pip-seed.out" mode="${mode}" bash "${WORK}/pip-seed-check.sh" >/dev/null 2>&1 || fail "pip-seed ${label}"
  [[ "$(cat "${WORK}/pip-seed.out")" == "seed_browser_pip_win=${want}" ]] || fail "pip-seed ${label} mismatch"
done
unset -f gh
PASS_COUNT=$((PASS_COUNT + 1))

soak_case() {
  local label="$1" want_rc="$2" ev="$3" inp="$4" want_val="$5" rc=0
  : > "${WORK}/soak.out"
  EVENT_NAME="${ev}" INPUT_REPEATS=1 INPUT_SUITES=all INPUT_ONLY_JOB="${inp}" GITHUB_OUTPUT="${WORK}/soak.out" \
    bash "${WORK}/soak-run.sh" 2>/dev/null || rc=$?
  [[ "$(( rc != 0 ))" -eq "${want_rc}" ]] || fail "soak ${label}: rc=${rc}"
  if [[ "${want_rc}" -eq 0 ]]; then
    [[ "$(awk -F= '$1=="only_job"{print $2}' "${WORK}/soak.out")" == "${want_val}" ]] || fail "soak ${label} value mismatch"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}
soak_case "dispatch-empty" 0 workflow_dispatch "" ""
soak_case "dispatch-all" 0 workflow_dispatch "all" ""
for j in updater updater-win updater-win-sfx win-installer-smoke native-ui native-ui-offline native-ui-win browser-mac browser-win patch-cold-check mobile; do
  soak_case "dispatch-${j}" 0 workflow_dispatch "${j}" "${j}"
done
soak_case "dispatch-invalid" 1 workflow_dispatch "bogus-job" ""
SOAK_RC=0
SOAK_ERR="$(EVENT_NAME=workflow_dispatch INPUT_ONLY_JOB=$'bad\n::warning::injected' GITHUB_OUTPUT="${WORK}/soak.out" bash "${WORK}/soak-run.sh" 2>&1)" || SOAK_RC=$?
[[ "${SOAK_RC}" -ne 0 && "${SOAK_ERR}" != *"injected"* && "${SOAK_ERR}" == *"::error::Invalid only_job input"* ]] || fail "soak multiline injection check failed"
PASS_COUNT=$((PASS_COUNT + 1))
for ev in pull_request merge_group push schedule; do soak_case "${ev}-ignores" 0 "${ev}" "native-ui-win" ""; done

RL="${WORK}/redlines"
mkdir -p "${RL}/ui/scripts" "${RL}/.github/scripts"
printf '#!/usr/bin/env bash\n' > "${RL}/.github/scripts/test-classify-ci-changes.sh"
printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$*"\n' > "${RL}/ui/scripts/check-pr-budget.sh"
git -C "${RL}" init -q && git -C "${RL}" add -A
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q -m base
RL_BASE="$(git -C "${RL}" rev-parse HEAD)"
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q --allow-empty -m group
RL_HEAD="$(git -C "${RL}" rev-parse HEAD)"
redlines() {
  local want_rc="$1" want_args="$2" got rc=0; shift 2
  got="$(cd "${RL}" && env -i PATH="${PATH}" HOME="${HOME}" "$@" bash -e "${WORK}/redlines-run.sh" 2>/dev/null)" || rc=$?
  [[ "$(( rc != 0 ))" -eq "${want_rc}" ]] && { [[ "${want_rc}" -ne 0 ]] || [[ "${got}" == "${want_args}" ]]; } \
    || fail "pr-redlines.yml base ($*): rc=${rc} got='${got}' want=${want_rc} '${want_args}'"
  PASS_COUNT=$((PASS_COUNT + 1))
}
redlines 0 "--require-base --merge-group ${RL_BASE}" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${RL_BASE}" MERGE_GROUP_HEAD_SHA="${RL_HEAD}" PR_BASE_SHA= PUSH_BEFORE_SHA="${RL_HEAD}"
redlines 1 "" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA= MERGE_GROUP_HEAD_SHA="${RL_HEAD}" PUSH_BEFORE_SHA="${RL_BASE}"
redlines 1 "" EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${RL_BASE}" MERGE_GROUP_HEAD_SHA="${RL_BASE}"
redlines 0 "--require-base ${RL_BASE}" EVENT_NAME=pull_request PR_BASE_SHA="${RL_BASE}" PUSH_BEFORE_SHA=
redlines 0 "--require-base ${RL_BASE}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_BASE}"
redlines 0 "--require-base HEAD~1" EVENT_NAME=push PUSH_BEFORE_SHA=0000000000000000000000000000000000000000
redlines 1 "" EVENT_NAME=workflow_dispatch PR_BASE_SHA="${RL_BASE}"
git -C "${RL}" -c user.name=t -c user.email=t@example.com commit -q --allow-empty -m "second pr"
redlines 0 "--require-base --merge-group ${RL_BASE}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_BASE}"
redlines 0 "--require-base ${RL_HEAD}" EVENT_NAME=push PUSH_BEFORE_SHA="${RL_HEAD}"
redlines 1 "" EVENT_NAME=push PUSH_BEFORE_SHA=deadbeefdeadbeefdeadbeefdeadbeefdeadbeef

rb_case() {
  local name="$1" want="$2" text="$3" missing="$4" rb="${WORK}/redlines-batch-$1" base rc=0 spec file lines message
  shift 4
  git clone -q --shared --no-checkout "${ROOT}" "${rb}"
  git -C "${rb}" checkout -q --detach "$(git -C "${ROOT}" rev-parse HEAD)"
  cp "${RL}/.github/scripts/test-classify-ci-changes.sh" "${rb}/.github/scripts/test-classify-ci-changes.sh"
  git -C "${rb}" -c user.name="Test" -c user.email=test@example.com commit -q -a -m "stub"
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
  [[ "${rc}" -eq "${want}" ]] || fail "pr-redlines batch (${name}): exit ${rc}, want ${want}
$(tail -5 "${rb}.log")"
  if [[ -n "${text}" ]] && ! grep -q -- "${text}" "${rb}.log"; then fail "${missing}"; fi
}
RB_RUNS=()
rb_case "two-700-prs" 0 '^NOTE: merge group diff (+1400 lines)' "batch push did not report cap" "docs/batch-a.txt:700:p1" "docs/batch-b.txt:700:p2" & RB_RUNS+=("$!")
rb_case "one-1400-pr" 1 "" "" "docs/batch-c.txt:1400:large" & RB_RUNS+=("$!")
rb_case "batch-tsx" 1 'zero-React red line violated' "batch .tsx not refused" "docs/batch-a.txt:700:p1" "ui/sample.tsx:3:p2" & RB_RUNS+=("$!")
RB_FAILED=0
for r in "${RB_RUNS[@]}"; do if wait "${r}"; then PASS_COUNT=$((PASS_COUNT + 1)); else RB_FAILED=$((RB_FAILED + 1)); fi; done
[[ "${RB_FAILED}" -eq 0 ]] || fail "${RB_FAILED} pr-redlines batch(es) failed"
}

part_judge() { # section 18: integration-required.py due/fail/skip/unknown/event/cron/only_job matrix
python3 -I -B - "${JUDGE}" <<'PY'
import contextlib, io, json, os, runpy, subprocess, sys
judge = sys.argv[1]
JOBS = ("updater", "updater-win", "updater-win-sfx", "win-installer-smoke", "native-ui", "native-ui-offline", "native-ui-win", "browser-mac", "browser-win", "patch-cold-check", "mobile")
FALSE = {k: "false" for k in ("updater", "updater_win", "updater_win_updater", "updater_win_sync", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "installer", "ui_mac", "ui_mac_pr", "ui_offline", "ui_win", "ui_win_pr", "browser", "browser_full", "run_extended_smoke", "leak_long", "patch_cold", "mobile")}
DUE = {"updater": "updater", "updater-win": "updater_win", "updater-win-sfx": "updater_win_sfx", "win-installer-smoke": "installer", "native-ui": "ui_mac",
       "native-ui-offline": "ui_offline", "native-ui-win": "ui_win", "browser-mac": "browser", "browser-win": "browser", "patch-cold-check": "patch_cold", "mobile": "mobile"}

def needs(outputs=None, changes="success", only_job="", **results):
    raw = outputs or {}
    outputs = {**FALSE, **raw}
    if outputs.get("updater_win") == "true" and "updater_win_updater" not in raw and "updater_win_sync" not in raw:
        outputs["updater_win_updater"] = "true"
        outputs["updater_win_sync"] = "true"
    if only_job: outputs["only_job"] = only_job
    n = {"changes": {"result": changes, "outputs": outputs if changes == "success" else {}}}
    for job in JOBS:
        due = changes == "success" and outputs.get(DUE[job]) == "true"
        n[job] = {"result": results.get(job.replace("-", "_"), "success" if due else "skipped"), "outputs": {}}
    return n

main = runpy.run_path(judge)["main"]
os.environ.pop("GITHUB_STEP_SUMMARY", None)

def run(n, event="merge_group", draft="", schedule_cron="", raw=None, cli=False):
    os.environ.update(NEEDS_JSON=raw if raw is not None else json.dumps(n), EVENT_NAME=event, PR_DRAFT=draft, SCHEDULE_CRON=schedule_cron)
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
    ("everything due and green", needs(ALL), {}, 0), ("docs only", needs(), {}, 0), ("push all green", needs(ALL), {"event": "push"}, 0),
    ("ui and browser green", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}), {}, 0),
    ("Mac desktop skipped", needs(ALL, browser_mac="skipped"), {}, 1), ("Windows desktop failed", needs(ALL, browser_win="failure"), {}, 1),
    ("changes failed", needs(changes="failure"), {}, 1), ("changes cancelled", needs(changes="cancelled"), {}, 1), ("changes skipped", needs(changes="skipped"), {}, 1),
    ("changes cancelled with outputs", {**needs(), "changes": {"result": "cancelled", "outputs": FALSE}}, {}, 1),
    ("output missing", {**needs(), "changes": {"result": "success", "outputs": {k: v for k, v in FALSE.items() if k != "patch_cold"}}}, {}, 1),
    ("output malformed", needs({"ui_mac": ""}), {}, 1), ("due job failed", needs(ALL, updater="failure"), {}, 1),
    ("due job cancelled", needs(ALL, native_ui_win="cancelled"), {}, 1), ("due job skipped", needs({"patch_cold": "true"}, patch_cold_check="skipped"), {}, 1),
    ("due mobile job failed", needs({"mobile": "true"}, mobile="failure"), {}, 1),
    ("due mobile job skipped", needs({"mobile": "true"}, mobile="skipped"), {}, 1),
    ("mq native-ui skipped", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}, native_ui="skipped"), {}, 1),
    ("mq native-ui-offline failed", needs({"ui_mac": "true", "ui_offline": "true", "ui_win": "true"}, native_ui_offline="failure"), {}, 1),
    ("push partial ui refresh", needs({"ui_offline": "true", "ui_win": "true"}), {"event": "push"}, 0),
    ("not-due job ran", needs(win_installer_smoke="success"), {}, 1), ("not-due job failed", needs(updater_win="failure"), {}, 1),
    ("sfx failed", needs({"updater_win": "true", "updater_win_sfx": "true"}, updater_win_sfx="failure"), {}, 1),
    ("sfx skipped", needs({"updater_win": "true", "updater_win_sfx": "true"}, updater_win_sfx="skipped"), {}, 1),
    ("sfx not due ran", needs(updater_win_sfx="success"), {}, 1),
    ("needs missing job", {k: v for k, v in needs(ALL).items() if k != "patch-cold-check"}, {}, 1),
    ("needs unknown job", {**needs(ALL), "new-job": {"result": "success", "outputs": {}}}, {}, 1),
]
PR_JOBS = {"updater", "updater-win", "native-ui-offline", "patch-cold-check", "mobile"}
PR_NARROW = PR_JOBS | {"native-ui-win", "native-ui", "updater-win-sfx"}
WARM = {"native-ui", "native-ui-offline", "native-ui-win", "updater-win", "win-installer-smoke", "patch-cold-check"}
for label, event, draft, cron, outputs, only_job, due in (
    ("ready PR narrow", "pull_request", "false", "", ALL, "", PR_NARROW),
    ("draft PR narrow", "pull_request", "true", "", ALL, "", PR_NARROW),
    ("ready PR base", "pull_request", "false", "", {**ALL, "ui_win_pr": "false", "ui_mac_pr": "false", "updater_win_sfx_pr": "false"}, "", PR_JOBS),
    ("UI non-Win PR", "pull_request", "false", "", {"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}, "", {"native-ui-offline"}),
    ("PR ui_offline-only", "pull_request", "false", "", {"ui_offline": "true"}, "", {"native-ui-offline"}),
    ("merge_group ui_offline-only", "merge_group", "", "", {"ui_offline": "true"}, "", {"native-ui-offline"}),
    ("UI Win PR", "pull_request", "false", "", {"ui_mac": "true", "ui_offline": "true", "ui_win": "true", "ui_win_pr": "true", "browser": "true"}, "", {"native-ui-offline", "native-ui-win"}),
    ("UI Mac PR", "pull_request", "false", "", {"ui_mac": "true", "ui_mac_pr": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}, "", {"native-ui-offline", "native-ui"}),
    ("SFX PR", "pull_request", "false", "", {"updater": "true", "updater_win": "true", "updater_win_updater": "true", "updater_win_sync": "false", "updater_win_sfx": "true", "updater_win_sfx_pr": "true", "installer": "true"}, "", {"updater", "updater-win", "updater-win-sfx"}),
    ("PR sync-only", "pull_request", "false", "", {"updater": "true", "updater_win": "true", "updater_win_updater": "false", "updater_win_sync": "true", "updater_win_sfx": "false", "mobile": "true"}, "", {"updater", "updater-win", "mobile"}),
    ("merge_group sync-only", "merge_group", "", "", {"updater": "true", "updater_win": "true", "updater_win_updater": "false", "updater_win_sync": "true", "updater_win_sfx": "false", "mobile": "true"}, "", {"updater", "updater-win", "mobile"}),
    ("PR updater-only", "pull_request", "false", "", {"updater": "true", "updater_win": "true", "updater_win_updater": "true", "updater_win_sync": "false", "updater_win_sfx": "true", "installer": "true"}, "", {"updater", "updater-win"}),
    ("Mobile-only PR", "pull_request", "false", "", {"mobile": "true"}, "", {"mobile"}),
    ("Mobile-only merge_group", "merge_group", "", "", {"mobile": "true"}, "", {"mobile"}),
    ("Mobile-only push", "push", "", "", {"mobile": "true"}, "", {"mobile"}),
    ("Mobile + UI PR", "pull_request", "false", "", {"mobile": "true", "ui_mac": "true", "ui_offline": "true", "ui_win": "true", "browser": "true"}, "", {"mobile", "native-ui-offline"}),
    ("queued group", "merge_group", "", "", ALL, "", set(JOBS)),
    ("verified push cold", "push", "", "", {**ALL, "browser": "false", "browser_full": "false", "run_extended_smoke": "false", "leak_long": "false", "updater_win_sfx": "false", "updater_win_sfx_pr": "false", "ui_mac_pr": "false", "ui_win_pr": "false"}, "", set(JOBS) - {"browser-mac", "browser-win", "updater-win-sfx"}),
    ("verified warm push", "push", "", "", FALSE, "", set()),
    ("scheduled warm", "schedule", "", "17 */4 * * *", {DUE[j]: "true" for j in WARM}, "", WARM),
    ("scheduled patrol", "schedule", "", "47 */4 * * *", {"ui_mac": "true", "ui_win": "true", "browser": "true", "leak_long": "true"}, "", {"native-ui", "native-ui-win", "browser-mac", "browser-win"}),
    ("idle schedule", "schedule", "", "", FALSE, "", set()),
    ("manual full", "workflow_dispatch", "", "", ALL, "", set(JOBS)),
    ("manual only browser-win", "workflow_dispatch", "", "", ALL, "browser-win", {"native-ui-win", "browser-win"}),
    ("manual only browser-mac", "workflow_dispatch", "", "", ALL, "browser-mac", {"native-ui", "browser-mac"}),
    ("manual only updater-win-sfx", "workflow_dispatch", "", "", ALL, "updater-win-sfx", {"updater-win-sfx"}),
    ("manual only mobile", "workflow_dispatch", "", "", ALL, "mobile", {"mobile"}),
):
    kw = dict(event=event, draft=draft, schedule_cron=cron)
    results = {j.replace("-", "_"): "success" if j in due else "skipped" for j in JOBS}
    cases.append((label, needs(outputs, only_job=only_job, **results), kw, 0))
    for job in JOBS:
        wrong = "skipped" if job in due else "success"
        cases.append((f"{label}: {job} {wrong}", needs(outputs, only_job=only_job, **{**results, job.replace("-", "_"): wrong}), kw, 1))
cases.extend([
    ("schedule with SFX", needs({"updater_win_sfx": "true"}, updater_win_sfx="skipped"), {"event": "schedule"}, 1),
    ("schedule with updater", needs({"updater": "true"}), {"event": "schedule"}, 1),
    ("schedule with mobile", needs({"mobile": "true"}), {"event": "schedule"}, 1),
    ("schedule cache with browser", needs({"browser": "true"}), {"event": "schedule", "schedule_cron": "17 */4 * * *"}, 1),
    ("schedule patrol missing leak_long", needs({"ui_mac": "true", "ui_win": "true", "browser": "true"}), {"event": "schedule", "schedule_cron": "47 */4 * * *"}, 1),
    ("schedule patrol extra updater", needs({"ui_mac": "true", "ui_win": "true", "browser": "true", "leak_long": "true", "updater": "true"}), {"event": "schedule", "schedule_cron": "47 */4 * * *"}, 1),
    ("schedule with leak_long", needs({"leak_long": "true"}), {"event": "schedule"}, 1),
    ("schedule with updater_mac", needs({"updater_mac": "true"}), {"event": "schedule"}, 1),
    ("schedule with ui_win_pr", needs({"ui_win_pr": "true"}), {"event": "schedule"}, 1),
    ("schedule with browser_full", needs({"browser_full": "true"}), {"event": "schedule"}, 1),
    ("schedule with run_extended_smoke", needs({"run_extended_smoke": "true"}), {"event": "schedule"}, 1),
    ("PR browser_full without browser", needs({"browser_full": "true"}), {"event": "pull_request"}, 1),
    ("PR run_extended_smoke without browser_full", needs({"browser": "true", "run_extended_smoke": "true"}), {"event": "pull_request"}, 1),
    ("PR ui_win_pr without ui_win", needs({"ui_win_pr": "true"}), {"event": "pull_request"}, 1),
    ("PR ui_mac_pr without ui_mac", needs({"ui_mac_pr": "true"}), {"event": "pull_request"}, 1),
    ("PR sfx_pr without sfx", needs({"updater_win_sfx_pr": "true"}), {"event": "pull_request"}, 1),
    ("PR updater_win_updater without updater_win", needs({"updater_win_updater": "true"}), {"event": "pull_request"}, 1),
    ("PR updater_win_sync without updater_win", needs({"updater_win_sync": "true"}), {"event": "pull_request"}, 1),
    ("PR updater_win with neither half", needs({"updater_win": "true", "updater_win_updater": "false", "updater_win_sync": "false"}), {"event": "pull_request"}, 1),
    ("push updater_win with only sync", needs({"updater_win": "true", "updater_win_updater": "false", "updater_win_sync": "true"}), {"event": "push"}, 1),
    ("push updater_win with only updater", needs({"updater_win": "true", "updater_win_updater": "true", "updater_win_sync": "false"}), {"event": "push"}, 1),
    ("schedule updater_win with only updater", needs({"updater_win": "true", "updater_win_updater": "true", "updater_win_sync": "false"}), {"event": "schedule", "schedule_cron": "17 */4 * * *"}, 1),
    ("empty dispatch", needs(), {"event": "workflow_dispatch"}, 1),
    ("dispatch unknown only_job", needs(ALL, only_job="nonexistent"), {"event": "workflow_dispatch"}, 1),
    ("PR with only_job", needs(ALL, only_job="native-ui-win"), {"event": "pull_request"}, 1),
    ("unknown event", needs(), {"event": "unknown"}, 1),
])
for label, n, kw, want in cases:
    rc, out = run(n, **kw, cli=label in {"everything due and green", "unknown event", "PR with only_job"})
    if rc != want:
        sys.exit(f"integration-required.py ({label}): exit {rc}, want {want}\n{out}")
for label, raw in (("empty", ""), ("bad json", "{"), ("list", "[]")):
    rc, out = run(None, raw=raw, cli=True)
    if rc != 1: sys.exit(f"NEEDS_JSON {label}: exit {rc}")
rc, out = run(needs(ALL, updater="failure", native_ui="cancelled"), cli=True)
if rc != 1 or any(w not in out for w in ("FAIL  updater: due, result 'failure'", "FAIL  native-ui: due, result 'cancelled'", "ok    patch-cold-check: success")):
    sys.exit(f"multi-failure report mismatch (rc={rc}):\n{out}")
PY
PASS_COUNT=$((PASS_COUNT + 1))
}

part_main() { # section 19: main-ci-reuse.py against local Actions stub + real Git history (queue/window/scheduled/cooldown/group-push)
python3 -I -B - "${SCRIPT}" "${REPO}" "${BASE_SHA}" "${DUMMY_BLOB}" <<'PY'
import contextlib, io, json, os, runpy, subprocess, sys, threading
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

script, repo, base, dummy_blob = sys.argv[1:]
helper = os.path.join(os.path.dirname(script), "main-ci-reuse.py")
entry = runpy.run_path(helper)
reuse_fn = entry["reuse"]
os.chdir(repo)

def commit_paths(*paths):
    env = dict(os.environ, GIT_INDEX_FILE=os.path.join(os.path.dirname(repo), "idx.main"))
    subprocess.run(["git", "-C", repo, "read-tree", base], check=True, env=env)
    updates = [x for p in paths for x in ("--cacheinfo", f"100644,{dummy_blob},{p}")]
    subprocess.run(["git", "-C", repo, "update-index", "--add", *updates], check=True, env=env)
    tree = subprocess.check_output(["git", "-C", repo, "write-tree"], text=True, env=env).strip()
    return subprocess.check_output(["git", "-C", repo, "commit-tree", tree, "-p", base, "-m", "fixture"], text=True).strip()

class Actions(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True
    def log_message(self, *args): pass
    def do_GET(self):
        self.server.clients.add(self.client_address)
        target = urlsplit(self.path)
        prefix = "/repos/fixture/fixture/actions/"
        params = parse_qs(target.query)
        if self.headers.get("Authorization") != "Bearer fixture" or not target.path.startswith(prefix):
            self.send_error(403); return
        path = target.path[len(prefix):]
        if path == "workflows/ci.yml/runs" and params.get("event") == ["merge_group"] and params.get("head_sha") == [self.server.head]:
            data = self.server.mq
        elif path == "workflows/ci.yml/runs" and params.get("branch") == ["main"] and "head_sha" not in params:
            data = self.server.main
        elif path in self.server.jobs:
            self.server.lookups.append(path); data = self.server.jobs[path]
        else:
            data = None
        if data is None:
            self.send_error(503); return
        body = json.dumps(data).encode()
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)

server = ThreadingHTTPServer(("127.0.0.1", 0), Actions)
threading.Thread(target=server.serve_forever, args=(0.01,), daemon=True).start()

mac = "Native GPU UI (Pion+Invar macOS Tests & AppKit Smoke)"
offline = "Native UI Offline Tests (C++20 Sanitizers & Python)"
win = "Native GPU UI (Pion+Invar Windows DLL & Win32 Embed Smoke)"
linux = "Pion Updater Tests"
writers = [mac, offline, win, linux, "Pion Updater Tests (Windows)", "Windows Single-File Pion+Invar SFX E2E Smoke", "Patch Manifest Cold Check", "Mobile Workspace (Pion+Invar Fast Check)"]
verified = {"updater", "updater_win", "installer", "ui_mac", "ui_offline", "ui_win", "patch_cold", "mobile"}
full = verified | {"browser", "browser_full", "run_extended_smoke", "leak_long", "updater_win_sfx", "updater_win_sfx_pr", "updater_mac", "ui_mac_pr", "ui_win_pr"}
scheduled = verified - {"updater", "mobile"}

def jobs(names): return {"jobs": [dict(name=n, conclusion="success" if n in names else "skipped") for n in writers]}
def mk_run(event, head, age=1, **fields):
    created = datetime.now(timezone.utc) - timedelta(hours=age)
    return dict(name="CI (Native UI & Updater)", event=event, head_sha=head if event == "merge_group" else base,
                head_branch="main", status="completed", conclusion="success", id=1,
                created_at=created.strftime("%Y-%m-%dT%H:%M:%SZ")) | fields

def check(label, head, want, mq="default", recent="default", succeeded=writers, ref="refs/heads/main", event="push", token="fixture", older=(), cli=False):
    group = mk_run("merge_group", head, head_branch="gh-readonly-queue/main/pr-1")
    warm = mk_run("push", head)
    server.head = head
    server.mq = {"workflow_runs": [group if mq == "default" else mq]} if mq else None
    server.main = {"workflow_runs": [warm] if recent == "default" else recent} if recent is not None else None
    server.jobs = {"runs/1/jobs": jobs(succeeded), "runs/3/jobs": jobs(older), "runs/2/jobs": jobs([]), "runs/4/jobs": None}
    server.lookups, server.clients = [], set()
    env = dict(os.environ, GITHUB_API_URL=f"http://127.0.0.1:{server.server_port}", GH_TOKEN=token,
               GITHUB_REF=ref, GITHUB_REPOSITORY="fixture/fixture", GITHUB_SHA=head, HEAD_SHA=head,
               EVENT_NAME=event, PUSH_BEFORE_SHA=base, REPO_DIR=repo, GITHUB_OUTPUT="")
    if cli:
        output = subprocess.check_output(["bash", script], env=env, text=True, stderr=subprocess.PIPE)
        parsed = dict(line.split("=") for line in output.splitlines())
        if parsed.get("updater_win_updater") != parsed.get("updater_win") or parsed.get("updater_win_sync") != parsed.get("updater_win"):
            sys.exit(f"{label}: push/schedule must keep updater_win_updater and updater_win_sync aligned with updater_win: {parsed}")
        active = {k for k, v in parsed.items() if v == "true" and k not in ("updater_win_updater", "updater_win_sync")}
    else:
        groups = scheduled if event == "schedule" else verified
        sys.argv = [helper, *(["--schedule"] if event == "schedule" else []), head, *sorted(groups)]
        os.environ.update(env)
        out = io.StringIO()
        with contextlib.redirect_stdout(out): entry["main"]()
        res = out.getvalue()
        skipped = set() if res == "run\n" else set(res.split())
        if not skipped <= full or res != (" ".join(sorted(skipped)) or "run") + "\n":
            sys.exit(f"{label}: malformed reuse output {res!r}")
        active = (scheduled if event == "schedule" else full) - skipped
    if active != want:
        sys.exit(f"main {event} {label}: got {active}, want {want}")

ci_head = commit_paths(".github/workflows/ci.yml")
group_ci = mk_run("merge_group", ci_head, head_branch="gh-readonly-queue/main/pr-1")
warm_ci = mk_run("push", ci_head)

# 1. Queue proof & bypass
for ev in ("push", "workflow_dispatch", "schedule"):
    check(ev, ci_head, {"ui_mac"} if ev == "workflow_dispatch" else set(), recent=[mk_run("push", ci_head, 0, id=2), mk_run(ev, ci_head)], cli=ev == "push")
for field, value in (("head_sha", base), ("status", "in_progress"), ("event", "push"), ("conclusion", "failure"),
                     ("name", "other"), ("head_branch", "gh-readonly-queue/other/pr-1"), ("head_branch", "main")):
    check(field, ci_head, full, mq={**group_ci, field: value})
check("API error", ci_head, full, mq=None, cli=True)
check("other branch", ci_head, full, ref="refs/heads/topic", cli=True)

# 2. Main history window, partial writers, mid-scan failure, 30-run scan cap, timeout
check("no-op runs", ci_head, verified, recent=[mk_run("push", ci_head, id=2)])
check("skipped writers", ci_head, verified, succeeded=[])
check("wrong branch", ci_head, verified, recent=[mk_run("push", ci_head, head_branch="topic")])
check("expired 4h", ci_head, verified - {"ui_mac", "ui_offline", "ui_win"}, recent=[mk_run("schedule", ci_head, 4)])
check("expired 24h", ci_head, verified, recent=[mk_run("schedule", ci_head, 24)])
check("unavailable commit", ci_head, verified, recent=[mk_run("push", ci_head, head_sha="0" * 40)])
for lbl, drop, succ in (("linux", {"updater"}, [linux]), ("mac", {"ui_mac"}, [mac]), ("offline", {"ui_offline"}, [offline]),
                        ("win", {"ui_win"}, [win]), ("all-ui", {"ui_mac", "ui_offline", "ui_win"}, [mac, offline, win])):
    check(lbl, ci_head, verified - drop, succeeded=succ)
history = [mk_run("push", ci_head, 2, id=3), warm_ci]
check("separate UI runs", ci_head, verified - {"ui_mac", "ui_offline", "ui_win"}, recent=history, succeeded=[mac], older=[offline, win])
check("independent windows", ci_head, verified - {"ui_mac", "ui_offline", "ui_win", "updater"}, recent=history, succeeded=[linux], older=[mac, offline, win])
check("workflow_dispatch does not shadow push ui_mac", ci_head, verified - {"ui_mac"},
      recent=[mk_run("workflow_dispatch", ci_head, 1, id=1), mk_run("push", ci_head, 2, id=3)], succeeded=[mac], older=[mac])
check("newest writer wins", ci_head, verified, recent=[history[0], mk_run("push", ci_head, head_sha="0" * 40)], older=writers)
check("main list unavailable", ci_head, verified, recent=None)
interrupted = [warm_ci, mk_run("push", ci_head, 2, id=4), mk_run("push", ci_head, 3, id=3)]
check("jobs API fails mid-scan", ci_head, verified - {"updater"}, recent=interrupted, succeeded=[linux], older=writers)
if server.lookups != ["runs/1/jobs", "runs/4/jobs"]: sys.exit(f"unexpected lookups: {server.lookups}")
check("scan cap", ci_head, verified, recent=[mk_run("push", ci_head, id=2)] * 30 + [mk_run("push", ci_head, 2)])
if len(server.lookups) != 30 or len(server.clients) != 1: sys.exit("must stop at 30 job lists on 1 HTTP connection")
def timeout_api(p):
    if "event=merge_group" in p: return {"workflow_runs": [group_ci]}
    if "branch=main" in p: return {"workflow_runs": interrupted}
    if p.startswith("runs/1/"): return jobs([linux])
    raise TimeoutError("deadline")
if reuse_fn(ci_head, False, verified, timeout_api, datetime.now(timezone.utc)) != (full - verified) | {"updater"}:
    sys.exit("timeout discarded queue proof or earlier hit")

# 3. Scheduled runs & per-path scheduled refresh
same = [mk_run("schedule", ci_head, 23, head_sha=ci_head)]
check("same SHA", ci_head, set(), event="schedule", recent=same, cli=True)
check("workflow_dispatch ui_mac not reused", ci_head, {"ui_mac"}, event="schedule", recent=[mk_run("workflow_dispatch", ci_head, 1, head_sha=ci_head)], cli=True)
check("partial", ci_head, scheduled - {"ui_mac", "ui_offline", "ui_win"}, event="schedule", recent=same, succeeded=[mac, offline, win], cli=True)
check("unavailable base", ci_head, scheduled, event="schedule", recent=[mk_run("push", ci_head, head_sha="0" * 40)])
check("expired", ci_head, scheduled, event="schedule", recent=[mk_run("push", ci_head, 24, head_sha=ci_head)])
check("API failure", ci_head, scheduled, event="schedule", recent=None)
check("missing token", ci_head, scheduled, event="schedule", recent=same, token="", cli=True)

for rel, want in (
    ("docs/guide.md", set()), ("ui/packages/zan_shell/src/sidebar.pion", {"ui_mac", "ui_offline", "ui_win"}),
    ("engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_stub.cc", {"ui_mac", "ui_offline", "ui_win", "patch_cold"}),
    ("ui/native/zan_remote_win.cpp", {"ui_offline", "ui_win"}), ("ui/scripts/run_win_ci.py", {"ui_offline", "ui_win"}),
    ("ui/native/zan_remote.m", {"ui_mac", "ui_offline"}), ("ui/scripts/build-mac-gpu.sh", {"ui_mac", "ui_offline"}),
    ("engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm", {"ui_mac", "ui_offline", "patch_cold"}),
    ("ui/packages/frame_log/desktop_linux.cpp", {"ui_offline"}), ("installer/ui/src/main.pion", {"installer"}),
    ("updater/pion/src/launcher.pion", {"updater_win", "installer"}), ("engine/VERSION", {"patch_cold"}),
    ("engine/scripts/verify-m159-headers.mjs", {"patch_cold"}), ("engine/patches/0001-startup-and-crash.patch", {"patch_cold"}),
    ("ui/deps.env", {"ui_mac", "ui_offline", "ui_win", "installer", "updater_win"}),
):
    h = commit_paths(rel)
    check(f"sched-{rel}", h, want, event="schedule", recent=[mk_run("push", h, 23)])
    check(f"sched-exp-{rel}", h, scheduled, event="schedule", recent=[mk_run("push", h, 24)])

# 4. Exact minute-boundary cooldowns, OS-isolated drift, 5h non-cooldown cap, separate OS histories
now = datetime(2026, 12, 23, 12, 0, 0, tzinfo=timezone.utc)
def active_at(head, age_mins):
    grp = mk_run("merge_group", head, head_branch="gh-readonly-queue/main/pr-1")
    ts = (now - timedelta(minutes=age_mins)).strftime("%Y-%m-%dT%H:%M:%SZ")
    rows = [dict(name="CI (Native UI & Updater)", event="push", head_sha=base, head_branch="main", status="completed", conclusion="success", id=10, created_at=ts)]
    def api(p):
        if "event=merge_group" in p: return {"workflow_runs": [grp]}
        if "branch=main" in p: return {"workflow_runs": rows}
        return jobs(writers)
    return verified - reuse_fn(head, False, verified, api, now)

sidebar_head = commit_paths(".github/workflows/ci.yml", "ui/packages/zan_shell/src/sidebar.pion")
for mins, want in ((29, set()), (30, {"ui_win"}), (59, {"ui_win"}), (60, {"ui_offline", "ui_win"}), (119, {"ui_offline", "ui_win"}), (120, {"ui_offline", "ui_win", "ui_mac"})):
    got = active_at(sidebar_head, mins)
    if got != want: sys.exit(f"cooldown shared {mins}m: got {got}, want {want}")

for rel in ("ui/native/zan_remote_win.cpp", "ui/scripts/run_win_ci.py", "ui/scripts/build-win-gpu.py",
            "ui/scripts/remote_win_gpu_test.cpp", "ui/scripts/real_browser/windows.py", "ui/packages/frame_log/desktop_win.cpp",
            "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc",
            "engine/overlay/gpu/command_buffer/service/shared_image/zan/zan_d3d11.cc"):
    want = {"ui_offline", "ui_win"} | ({"patch_cold"} if rel.startswith("engine/overlay/") else set())
    got = active_at(commit_paths(".github/workflows/ci.yml", rel), 150)
    if got != want: sys.exit(f"cooldown win {rel}: got {got}, want {want}")
for rel in ("ui/native/zan_remote.m", "ui/scripts/build-mac-gpu.sh", "ui/scripts/appkit_smoke.m",
            "ui/scripts/remote_test.sh", "ui/scripts/little_zan_present_test.mm", "ui/scripts/real_browser/mac.py",
            "ui/packages/frame_log/desktop_mac.mm", "engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm",
            "engine/overlay/chrome/browser/ui/zan/zan_mac_menu_policy.h", "engine/overlay/gpu/command_buffer/service/shared_image/zan/zan_metal.mm"):
    want = {"ui_offline", "ui_mac"} | ({"patch_cold"} if rel.startswith("engine/overlay/") else set())
    got = active_at(commit_paths(".github/workflows/ci.yml", rel), 150)
    if got != want: sys.exit(f"cooldown mac {rel}: got {got}, want {want}")
if active_at(commit_paths(".github/workflows/ci.yml", "ui/packages/frame_log/desktop_linux.cpp"), 150) != {"ui_offline"}:
    sys.exit("cooldown linux failed")
if active_at(ci_head, 150) != set(): sys.exit("cooldown nodrift 150m failed")
if active_at(ci_head, 300) != {"updater", "updater_win", "installer", "patch_cold", "mobile"}: sys.exit("cooldown nodrift 300m failed")
if active_at(commit_paths(".github/workflows/ci.yml", "ui/native/zan_remote_win.cpp"), 300) != verified - {"ui_mac"}: sys.exit("5h win drift failed")
if active_at(commit_paths(".github/workflows/ci.yml", "ui/native/zan_remote.m"), 300) != verified - {"ui_win"}: sys.exit("5h mac drift failed")

# Separate OS cooldown histories: mac 10m ago, offline+win 70m ago
grp_sb = mk_run("merge_group", sidebar_head, head_branch="gh-readonly-queue/main/pr-1")
ts10 = (now - timedelta(minutes=10)).strftime("%Y-%m-%dT%H:%M:%SZ")
ts70 = (now - timedelta(minutes=70)).strftime("%Y-%m-%dT%H:%M:%SZ")
def sep_api(p):
    if "event=merge_group" in p: return {"workflow_runs": [grp_sb]}
    if "branch=main" in p: return {"workflow_runs": [
        dict(name="CI (Native UI & Updater)", event="push", head_sha=base, head_branch="main", status="completed", conclusion="success", id=11, created_at=ts10),
        dict(name="CI (Native UI & Updater)", event="push", head_sha=base, head_branch="main", status="completed", conclusion="success", id=12, created_at=ts70)]}
    return jobs([mac] if p.startswith("runs/11/") else [offline, win, linux, "Pion Updater Tests (Windows)", "Windows Single-File Pion+Invar SFX E2E Smoke", "Patch Manifest Cold Check", "Mobile Workspace (Pion+Invar Fast Check)"])
if verified - reuse_fn(sidebar_head, False, verified, sep_api, now) != {"ui_offline", "ui_win"}:
    sys.exit("separate OS cooldown histories failed")

# 5. Group-push & full-invalidation inputs (with and without queue proof)
for rel in ("ui/deps.env", "updater/pion/pion.toml", "updater/pion/pion.lock"):
    h = commit_paths(".github/workflows/ci.yml", rel)
    check(rel, h, verified)
    check(f"{rel}-no-mq", h, full, mq=None, cli=True)
for rel, want10, want60 in (
    ("engine/VERSION", {"patch_cold"}, {"patch_cold"}), ("engine-manifest.json", {"patch_cold"}, {"patch_cold"}),
    ("engine/patches/manifest.json", {"patch_cold"}, {"patch_cold"}), ("engine/scripts/verify-m159-headers.mjs", {"patch_cold"}, {"patch_cold"}),
    ("engine/patches/0001-startup-and-crash.patch", {"patch_cold"}, {"patch_cold"}),
    ("engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_stub.cc", {"patch_cold"}, None),
    ("ui/packages/shell_ui/pion.lock", {"ui_mac", "ui_win"}, {"ui_mac", "ui_win", "ui_offline"}),
    ("ui/packages/zan_shell/pion.lock", {"ui_mac", "ui_win"}, {"ui_mac", "ui_win", "ui_offline"}),
    ("ui/scripts/deps-icons.sh", {"ui_mac", "ui_win", "ui_offline"}, {"ui_mac", "ui_win", "ui_offline"}),
    ("ui/scripts/icon_map.txt", {"ui_mac", "ui_win", "ui_offline"}, {"ui_mac", "ui_win", "ui_offline"}),
    ("installer/ui/src/main.pion", {"ui_mac"}, {"ui_mac"}),
    ("mobile/deps.env", {"mobile"}, {"mobile"}),
    ("mobile/pion.lock", {"mobile"}, {"mobile"}),
    ("mobile/packaging/host_entry/pion.toml", {"mobile"}, {"mobile"}),
    ("mobile/packaging/host_entry/pion.lock", {"mobile"}, {"mobile"}),
):
    h = commit_paths(".github/workflows/ci.yml", rel)
    if active_at(h, 10) != want10: sys.exit(f"group-push {rel} at 10m: got {active_at(h, 10)}, want {want10}")
    if want60 is not None:
        check(f"group-push-{rel}", h, want60)
        check(f"group-push-{rel}-no-mq", h, full, mq=None, cli=True)

server.shutdown()
server.server_close()
PY
PASS_COUNT=$((PASS_COUNT + 1))
}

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
[[ "${#FAILED_PARTS[@]}" -eq 0 ]] || fail "${FAILED_PARTS[*]} failed (above)"
for PART in "${PARTS[@]}"; do PASS_COUNT=$((PASS_COUNT + $(cat "${WORK}/${PART}.passed"))); done
BULK_BYTES="$(cat "${WORK}/bulk_bytes")"
echo "test-classify-ci-changes: PASS (${PASS_COUNT} checks, bulk_bytes=${BULK_BYTES})"
