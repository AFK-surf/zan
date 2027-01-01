#!/usr/bin/env bash
# Classify changed repository paths for .github/workflows/ci.yml using
# coarse directory boundaries with fail-closed defaults for unknown paths.
#
# Inputs (via environment variables):
#   EVENT_NAME       GitHub event name (defaults to $GITHUB_EVENT_NAME)
#   SCHEDULE_CRON    github.event.schedule cron string (distinguishes 4h cache warm vs 4h full patrol)
#   PR_BASE_SHA      pull_request.base.sha
#   PUSH_BEFORE_SHA  push event before SHA
#   MERGE_GROUP_BASE_SHA  merge_group.base_sha (the target branch tip the queued group is built on)
#   HEAD_SHA         commit SHA being tested (defaults to ${GITHUB_SHA:-HEAD}; merge_group.head_sha in a merge group)
#   REPO_DIR         git repository root (defaults to ".")
#   GITHUB_OUTPUT    if set, outputs are appended here; otherwise printed to stdout
#   GH_TOKEN         read-only Actions token for main pushes and scheduled runs
#
# Outputs: updater, updater_win, updater_win_updater, updater_win_sync, updater_win_sfx, updater_win_sfx_pr, updater_mac, installer, ui_mac, ui_mac_pr, ui_offline, ui_win, ui_win_pr, browser, browser_full, run_extended_smoke, leak_long, patch_cold, mobile (which jobs and steps run; see the
# end of this script). updater is the Linux job (Pion updater tests, Node script checks); updater_win
# runs Windows updater/sync checks. updater_win_updater gates updater/pion checks inside updater-win and
# updater_win_sync gates sync/pion checks inside updater-win (both stay enabled on push/schedule/workflow_dispatch
# and fail-open paths so main always saves a complete CAS). updater_win_sfx follows updater/installer/deps/unknown
# paths only (decoupled from sync/*, which test-win-machine-installer.ps1 never builds or runs) except for
# scheduled or queue-verified cache refreshes, and updater_win_sfx_pr narrows pull_request runs of updater-win-sfx
# to dep pins, updater manifests/locks, and SFX scripts.
# updater_mac runs updater/pion's tests inside native-ui on macOS (for updater/pion/**, ui/deps.env, unknown paths,
# push, workflow_dispatch, or empty diffs).
# ui_mac_pr narrows pull_request runs of native-ui to dep pins, UI manifests/locks, and macOS harness/build paths.
# ui_win_pr narrows pull_request runs of native-ui-win to dep pins, UI manifests/locks, and Windows-specific UI/reach-cache/overlay/CI paths.
# browser is the real browser cases on two desktops after each native UI job; browser_full escalates merge_group
# real browser runs from smoke to full when high-impact real-browser test/host-contract/dep-pin paths change;
# run_extended_smoke also enables the extended_smoke desktop job in merge_group for dep-pin, real-browser
# harness, and engine-manifest.json host-cut changes (pull_request continues skipping heavy browser jobs). patch_cold runs
# patch-manifest.mjs cold-check on the pinned Chromium commit for what the patch applier reads. mobile runs the fast
# mobile/ Pion+Invar workspace check on Linux.
set -euo pipefail

EVENT_NAME="${EVENT_NAME:-${GITHUB_EVENT_NAME:-}}"
PR_BASE_SHA="${PR_BASE_SHA:-}"
PUSH_BEFORE_SHA="${PUSH_BEFORE_SHA:-}"
MERGE_GROUP_BASE_SHA="${MERGE_GROUP_BASE_SHA:-}"
HEAD_SHA="${HEAD_SHA:-${GITHUB_SHA:-HEAD}}"
REPO_DIR="${REPO_DIR:-.}"
ZERO_SHA="0000000000000000000000000000000000000000"

CHANGED_RAW="$(mktemp)"
trap 'rm -f "${CHANGED_RAW}"' EXIT

emit_outputs() {
  local updater="$1" updater_win="$2" installer="$3" ui_mac="$4" ui_offline="$5" ui_win="$6" ui_win_pr="$7" browser="$8" leak_long="$9" patch_cold="${10}" updater_win_sfx="${11}" updater_mac="${12}" ui_mac_pr="${13}" updater_win_sfx_pr="${14}" mobile="${15}" browser_full="${16}" run_extended_smoke="${17}" updater_win_updater="${18}" updater_win_sync="${19}"
  local lines
  lines="$(printf 'updater=%s\nupdater_win=%s\nupdater_win_updater=%s\nupdater_win_sync=%s\nupdater_win_sfx=%s\nupdater_win_sfx_pr=%s\nupdater_mac=%s\ninstaller=%s\nui_mac=%s\nui_mac_pr=%s\nui_offline=%s\nui_win=%s\nui_win_pr=%s\nbrowser=%s\nbrowser_full=%s\nrun_extended_smoke=%s\nleak_long=%s\npatch_cold=%s\nmobile=%s' \
    "${updater}" "${updater_win}" "${updater_win_updater}" "${updater_win_sync}" "${updater_win_sfx}" "${updater_win_sfx_pr}" "${updater_mac}" "${installer}" "${ui_mac}" "${ui_mac_pr}" "${ui_offline}" "${ui_win}" "${ui_win_pr}" "${browser}" "${browser_full}" "${run_extended_smoke}" "${leak_long}" "${patch_cold}" "${mobile}")"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    printf '%s\n' "${lines}" >> "${GITHUB_OUTPUT}"
  else
    printf '%s\n' "${lines}"
  fi
}

fallback_all_true() {
  echo "Fallback to full CI matrix: $1" >&2
  emit_outputs true true true true true true true true true true true true true true true true true true true
  exit 0
}

# Only an exact main push or scheduled run can drop work. Resolve the writer groups
# selected by this diff in one pass over recent runs, without executing API output.
emit_main_plan() {
  local key helper skip
  local args=("$@" "${HEAD_SHA}")
  local groups=()
  for key in updater updater_win installer ui_mac ui_offline ui_win patch_cold mobile; do
    if [[ "${!key}" == true ]]; then groups+=("${key}"); fi
  done
  if [[ "${GITHUB_REF:-}" == refs/heads/main && "${GITHUB_SHA:-}" == "${HEAD_SHA}" &&
        -n "${GH_TOKEN:-}" && "${#groups[@]}" -gt 0 ]]; then
    helper="$(cd "$(dirname "$0")" && pwd)/main-ci-reuse.py"
    skip="$(cd "${REPO_DIR}" && python3 -I -B "${helper}" "${args[@]}" "${groups[@]}")" || skip=run
    echo "Main CI reuse for ${HEAD_SHA}: ${skip}" >&2
    for key in updater updater_win updater_win_updater updater_win_sync updater_win_sfx updater_win_sfx_pr updater_mac installer ui_mac ui_mac_pr ui_offline ui_win ui_win_pr browser browser_full run_extended_smoke leak_long patch_cold mobile; do
      if [[ " ${skip} " == *" ${key} "* ]]; then printf -v "${key}" false; fi
    done
  fi
  # main push and scheduled cache-warm runs must run both halves whenever updater-win runs so
  # pack-ci --used-since never evicts the other half from the shared main CAS snapshot.
  if [[ "${updater_win}" == true ]]; then
    updater_win_updater=true
    updater_win_sync=true
  else
    updater_win_updater=false
    updater_win_sync=false
  fi
  emit_outputs "${updater}" "${updater_win}" "${installer}" "${ui_mac}" "${ui_offline}" "${ui_win}" "${ui_win_pr}" "${browser}" "${leak_long}" "${patch_cold}" "${updater_win_sfx}" "${updater_mac}" "${ui_mac_pr}" "${updater_win_sfx_pr}" "${mobile}" "${browser_full}" "${run_extended_smoke}" "${updater_win_updater}" "${updater_win_sync}"
}

case "${EVENT_NAME}" in
  pull_request) BASE_SHA="${PR_BASE_SHA}" ;;
  push) BASE_SHA="${PUSH_BEFORE_SHA}" ;;
  merge_group) BASE_SHA="${MERGE_GROUP_BASE_SHA}" ;;
  schedule)
    if [[ "${SCHEDULE_CRON:-}" == "47 */4 * * *" ]]; then
      emit_outputs false false false true false true false true true false false false false false false false false false false
      exit 0
    fi
    updater=false updater_win=true updater_win_updater=true updater_win_sync=true updater_win_sfx=false updater_win_sfx_pr=false updater_mac=false installer=true ui_mac=true ui_mac_pr=false ui_offline=true ui_win=true ui_win_pr=false browser=false browser_full=false run_extended_smoke=false leak_long=false patch_cold=true mobile=false
    emit_main_plan --schedule
    exit 0
    ;;
  workflow_dispatch) emit_outputs true true true true true true true true true true true true true true true true true true true; exit 0 ;;
  *) fallback_all_true "event '${EVENT_NAME}' has no diff base" ;;
esac

if [[ -z "${BASE_SHA}" || "${BASE_SHA}" == "${ZERO_SHA}" ]]; then
  fallback_all_true "empty or all-zero base SHA for event '${EVENT_NAME}'"
fi
if [[ -z "${HEAD_SHA}" ]]; then
  fallback_all_true "empty HEAD SHA"
fi
if ! git -C "${REPO_DIR}" cat-file -e "${BASE_SHA}^{commit}" 2>/dev/null; then
  fallback_all_true "base commit '${BASE_SHA}' is not reachable locally"
fi
if ! git -C "${REPO_DIR}" cat-file -e "${HEAD_SHA}^{commit}" 2>/dev/null; then
  fallback_all_true "head commit '${HEAD_SHA}' is not reachable locally"
fi

# Seal the successful diff with an empty record (never a Git path). Checksum
# the producer's bytes, independently of the file the leak gate reads.
diff_sum="$(
  { git -C "${REPO_DIR}" diff -z --no-renames --name-only "${BASE_SHA}" "${HEAD_SHA}" && printf '\0'; } |
    tee "${CHANGED_RAW}" | cksum
)"
chmod 400 "${CHANGED_RAW}"

updater=false
updater_win=false
updater_win_updater=false
updater_win_sync=false
updater_win_sfx=false
updater_win_sfx_pr=false
updater_mac=false
installer=false
ui=false
ui_offline=false
ui_mac_pr=false
ui_win_pr=false
browser=false
browser_full=false
run_extended_smoke=false
patch_cold=false
mobile=false
seen=0

echo "Changed files (${EVENT_NAME} ${BASE_SHA:0:12}..${HEAD_SHA:0:12}):" >&2
while :; do
  IFS= read -r -d '' p || fallback_all_true "incomplete changed paths"
  [[ -n "$p" ]] || break
  seen=1
  printf '%s\n' "${p}" >&2
  case "${p}" in
    engine/scripts/*|engine/patches/*|engine/overlay/*|engine-manifest.json)
      # what patch-manifest.mjs cold-check reads: the patch applier and every script beside it
      # it may load, the declared surface and patches, the overlay it copies, and the pinned Chromium commit.
      # test-classify-ci-changes.sh holds this arm to the files the applier really reads.
      patch_cold=true
      ;;
  esac
  case "${p}" in
    docs/*|site/*|scripts/site/*|*.md|LICENSE|.gitignore|.github/workflows/pages.yml)
      continue
      ;;
    mobile/*|.github/workflows/ios-testflight.yml)
      mobile=true
      ;;
    ui/deps.env)
      # Both updater parity steps also read the Pion pin from ui/deps.env.
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sync=true
      updater_win_sfx=true
      updater_mac=true
      installer=true
      ui=true
      browser=true
      ;;
    engine/overlay/chrome/browser/ui/zan/zan_*_abi.h|engine/overlay/chrome/browser/ui/zan/zan_remote_api.h|engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h|engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h|engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h)
      # the ABI headers (embed, diagnostics): the engine files the native library and its harnesses are built from
      updater=true
      ui=true
      browser=true
      ;;
    engine/overlay/*|engine/patches/*|engine/scripts/patch-manifest.mjs|engine/scripts/patch-manifest.test.mjs)
      # What the engine is built from: the offline tests compile it (ui) and the Linux job checks its scripts
      # (updater), but the real browser cases run the released engine that engine-manifest.json names and see none of
      # it. test-classify-ci-changes.sh holds this arm and the one above to what the native UI and those cases read.
      updater=true
      ui=true
      ;;
    engine/*|engine-manifest.json|scripts/release/native-host-check.mjs)
      updater=true
      ui=true
      browser=true
      ;;
    updater/pion/src/platform_mac*.pion|updater/pion/src/update_workflow*.pion|updater/pion/src/update_command.pion|updater/pion/src/relaunch_test.pion)
      # the updater's macOS branches: native-ui runs updater/pion's tests on macos-15, the one runner where its
      # macOS-only tests (quarantine through xattr) run. test-classify-ci-changes.sh holds every updater/pion/src file
      # that branches on macOS to this arm.
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sfx=true
      updater_mac=true
      installer=true
      ui=true
      ;;
    updater/pion/*)
      # Keep ui=false so standalone non-macOS-branch updater PRs do not occupy macos-15, while still setting
      # updater_mac=true so any mixed updater/pion + UI PR runs the full updater/pion suite on macOS.
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sfx=true
      updater_mac=true
      installer=true
      ;;
    scripts/release/win-pion-env.ps1)
      # Shared by both updater/pion and sync/pion inside updater-win (as well as installer/SFX jobs).
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sync=true
      updater_win_sfx=true
      installer=true
      ;;
    updater/*|installer/*|scripts/release/*)
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sfx=true
      installer=true
      ;;
    sync/pion/core/*)
      # mobile/packages/mobile_core consumes sync/pion/core via local path dependency.
      # Neither updater/pion nor test-win-machine-installer.ps1 reads sync/*, so keep
      # updater_win_updater and updater_win_sfx false for sync-only PR/merge_group diffs.
      updater=true
      updater_win=true
      updater_win_sync=true
      mobile=true
      ;;
    sync/*)
      updater=true
      updater_win=true
      updater_win_sync=true
      ;;
    ui/scripts/deps-icons.sh|ui/scripts/gen_icon_pack.py|ui/scripts/icon_map.txt|ui/scripts/icon_pack_empty/*|ui/scripts/icon_pack_invar_icons/*)
      # the icon pack both native interfaces draw (the shell's and the Setup's); the Linux updater job's
      # packaging.test.mjs runs deps-icons.sh through fetch-deps.sh
      updater=true
      installer=true
      ui=true
      browser=true
      ;;
    ui/scripts/verify-native-ui.sh|ui/scripts/check-pr-budget.sh|ui/scripts/build-mac-gpu.sh)
      # a ui/* path, and what answers leak_long / PR red-line / macOS GPU export tests: updater runs packaging.test.mjs
      updater=true
      ui=true
      browser=true
      ;;
    ui/scripts/real_browser/multi_profile_sync_e2e.py|\
    ui/scripts/real_browser/pin_sync_two_profiles.py|\
    ui/scripts/real_browser/sync_five_scopes_e2e.py|\
    ui/scripts/real_browser/*_test.py)
      # Dispatch-only sync E2E scripts (run only via workflow_dispatch sync_five_scopes) and
      # direct real_browser offline Python unit tests: run native-ui-offline for syntax/unit checks
      # without triggering native-ui, native-ui-win, or desktop browser VMs.
      case "${p#ui/scripts/real_browser/}" in
        */*)
          ui=true
          browser=true
          ;;
        *)
          ui_offline=true
          continue
          ;;
      esac
      ;;
    ui/scripts/*_test.py|ui/scripts/*_test.cc|ui/scripts/*_test.cc.in)
      # an offline test beside its runners: the native UI jobs run it (native-ui-offline on Linux, native-ui-win) and
      # the real browser cases never read it
      # (a path below ui/scripts/, real_browser/ among them, is not one of these)
      ui=true
      case "${p#ui/scripts/}" in
        */*) browser=true ;;
      esac
      ;;
    ui/packages/zan_shell/src/onboarding_cat.metal)
      # Shared 3D onboarding cat Metal shader: mobile_cat_metal_test.pion compares against it byte-for-byte.
      ui=true
      browser=true
      mobile=true
      ;;
    ui/*)
      ui=true
      browser=true
      ;;
    .github/scripts/classify-ci-changes.sh|.github/scripts/test-classify-ci-changes.sh|.github/scripts/integration-required.py|.github/workflows/pr-redlines.yml)
      # the Linux updater job runs packaging.test.mjs, which holds pr-redlines.yml to running test-classify-ci-changes.sh
      updater=true
      ;;
    *)
      # Fail-closed: any unknown path, ci.yml, release.yml, .github/actions/*, other .github/scripts/*, etc.
      updater=true
      updater_win=true
      updater_win_updater=true
      updater_win_sync=true
      updater_win_sfx=true
      updater_win_sfx_pr=true
      updater_mac=true
      installer=true
      ui=true
      ui_mac_pr=true
      ui_win_pr=true
      browser=true
      browser_full=true
      run_extended_smoke=true
      patch_cold=true
      mobile=true
      ;;
  esac
  case "${p}" in
    ui/deps.env|\
    ui/packages/zan_shell/pion.lock|\
    ui/scripts/real_browser/*|\
    engine-manifest.json|\
    engine/scripts/e2e-*.mjs|\
    engine/overlay/chrome/browser/ui/zan/zan_*_abi.h|\
    engine/overlay/chrome/browser/ui/zan/zan_remote_api.h|\
    engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h|\
    engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h|\
    engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h)
      # High-impact real-browser test/host-contract/dep-pin paths: escalate merge_group browser runs to tier=full.
      browser_full=true
      ;;
  esac
  case "${p}" in
    ui/deps.env|\
    ui/packages/zan_shell/pion.lock|\
    ui/scripts/real_browser/*|\
    engine-manifest.json)
      # Dependency pin bumps, zan_shell lockfile updates, real-browser harness changes, and
      # host-cut manifest updates: run extended_smoke on both desktops in merge_group.
      run_extended_smoke=true
      ;;
  esac
  case "${p}" in
    ui/deps.env|\
    ui/packages/*/pion.toml|ui/packages/*/pion.lock|\
    ui/scripts/run_win_*|ui/scripts/*pion_reach*|ui/scripts/win_*|ui/scripts/*_win_*|ui/scripts/*_win.*|\
    ui/scripts/build-win-*|\
    ui/scripts/compact_header_policy_test.*|\
    ui/scripts/real_browser/windows.py|\
    ui/native/win_*|ui/native/*_win_*|ui/native/*_win.*|\
    ui/packages/*_win.*|ui/packages/*/win_*|ui/packages/*_win_*|\
    engine/patches/*windows*|\
    engine/overlay/*_win.*|engine/overlay/*/win_*|engine/overlay/*_win_*)
      # Dep pins, UI manifests/locks, and Windows-specific UI/reach-cache/overlay/patch paths:
      # run native-ui-win on pull requests too so Windows-only regressions do not wait until the merge queue.
      ui_win_pr=true
      ;;
  esac
  case "${p}" in
    ui/deps.env|\
    ui/packages/*/pion.toml|ui/packages/*/pion.lock|\
    ui/scripts/popup_pointer_test.*|ui/scripts/build-mac-*)
      # Dependency pin bumps, UI manifests/locks, and macOS harness/build paths: run native-ui on pull requests too
      # so macOS-only regressions do not wait until the merge queue.
      ui_mac_pr=true
      ;;
  esac
  case "${p}" in
    ui/deps.env|\
    updater/pion/pion.toml|updater/pion/*/pion.toml|updater/pion/pion.lock|updater/pion/*/pion.lock|\
    scripts/release/test-win-machine-installer.ps1|scripts/release/package-win-sfx.mjs)
      # ui/deps.env pin bumps, updater Pion manifests/locks, and Windows SFX scripts: run updater-win-sfx on pull
      # requests too so SFX regressions do not wait until the merge queue.
      updater_win_sfx_pr=true
      ;;
  esac
done < "${CHANGED_RAW}"

if [[ "${seen}" -eq 0 ]]; then
  echo "(none)" >&2
  updater_mac=true
fi

# leak_long: whether the native UI job runs the long form of its leak gate too. ui/scripts/verify-native-ui.sh holds
# the list of paths that is due for and exits 0 only when this range changes none of them; the script missing or
# failing leaves it due.
leak_long=true
gate="${REPO_DIR}/ui/scripts/verify-native-ui.sh"
if [[ "$seen" == 0 ]]; then
  if bash "$gate" --leak-long-not-due "$BASE_SHA" "$HEAD_SHA"; then leak_long=false; fi
elif answer="$(bash "$gate" --leak-long-from-diff "$CHANGED_RAW" "$diff_sum")" && [[ "$answer" == not-due ]]; then
  leak_long=false
fi

if [[ "${updater_win_updater}" == true || "${updater_win_sync}" == true ]]; then
  updater_win=true
fi
ui_mac=$ui
if [[ "${ui}" == true ]]; then
  ui_offline=true
fi
ui_win=$ui
if [[ "${EVENT_NAME}" == push ]]; then
  updater_mac=true
  emit_main_plan
else
  emit_outputs "${updater}" "${updater_win}" "${installer}" "${ui_mac}" "${ui_offline}" "${ui_win}" "${ui_win_pr}" "${browser}" "${leak_long}" "${patch_cold}" "${updater_win_sfx}" "${updater_mac}" "${ui_mac_pr}" "${updater_win_sfx_pr}" "${mobile}" "${browser_full}" "${run_extended_smoke}" "${updater_win_updater}" "${updater_win_sync}"
fi
