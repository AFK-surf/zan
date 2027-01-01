#!/usr/bin/env bash
# Verify that a reused Release Zan workflow run's head_sha (RUN_SHA) is safe to publish
# for TAG against TARGET_SHA, and extract its engine-manifest.json metadata.
#
# Also supports:
#   - `--verify-zip-digest <art_name> <art_id> <art_digest> <zip_path>`:
#     fail-closed verify that an Actions artifact digest is a valid `sha256:<64hex>` and
#     matches the downloaded zip file.
#   - `--check-merge-window <lock_spec> <target_sha>`:
#     fail-closed merge_group guard during a release publish window (`ZAN_RELEASE_PUBLISH_LOCK`,
#     formatted `<version>@<40-char-lowercase-hex-sha>`). Reuses the exact same release execution
#     surface diff check against `<candidate_sha>..<target_sha>`.
#
# Rules:
#   - RUN_SHA and TARGET_SHA must be full 40-char lowercase hex commit SHAs.
#   - If refs/tags/${TAG} already exists, RUN_SHA must equal refs/tags/${TAG}^{commit}.
#   - If refs/tags/${TAG} does not exist (new tag):
#       * WORKFLOW_REF must be refs/heads/main (non-main dispatches are rejected).
#       * TRUSTED_MAIN_REF (default refs/remotes/origin/main) must resolve to a commit.
#       * RUN_SHA must be an ancestor of BOTH TARGET_SHA and TRUSTED_MAIN_REF.
#   - Metadata (appVersion, engineVersion) is always read from ${RUN_SHA}:engine-manifest.json,
#     never requiring HEAD:engine-manifest.json to remain identical.
#
# Inputs (env):
#   RUN_SHA           head_sha of the prior release workflow run (required)
#   TARGET_SHA        current workflow commit SHA (required)
#   TAG               release tag name, e.g. v0.4.7 (required)
#   WORKFLOW_REF      current workflow ref, e.g. refs/heads/main (required when creating new tag)
#   TRUSTED_MAIN_REF  trusted main ref to anchor ancestry (default "refs/remotes/origin/main")
#   REUSE_RUN_ID      workflow run ID for diagnostics (optional)
#   REPO_DIR          git repository path (default ".")
#   MANIFEST_OUT      optional path to write ${RUN_SHA}:engine-manifest.json
#   GITHUB_OUTPUT     if set, appends artifact_sha/app_version/engine_version; else prints to stdout
set -euo pipefail

extract_env_var() {
  local rev="$1"
  local file="$2"
  local key="$3"
  local content val
  if ! content="$(git -C "${REPO_DIR}" show "${rev}:${file}" 2>/dev/null)"; then
    echo "ERROR: failed to read ${rev}:${file} for ${key} (fail-closed)" >&2
    return 1
  fi
  # Match shell `source` semantics: last non-comment KEY= assignment wins.
  if ! val="$(printf '%s\n' "${content}" | awk -v key="${key}" '$0 ~ "^[[:space:]]*" key "=" {line=$0; sub("^[[:space:]]*" key "=", "", line); gsub(/[[:space:]\r]/, "", line); val=line} END{printf "%s", val}')"; then
    echo "ERROR: failed to parse ${key} from ${rev}:${file} (fail-closed)" >&2
    return 1
  fi
  printf '%s' "${val}"
}

# Populates global BLOCKED_CHANGES array with release execution surface paths changed between
# from_sha and to_sha. Returns 0 on successful scan, 1 on git diff failure (fail-closed).
collect_blocked_release_surface_changes() {
  local from_sha="$1"
  local to_sha="$2"
  BLOCKED_CHANGES=()
  if [[ "${from_sha}" == "${to_sha}" ]]; then
    return 0
  fi

  local diff_paths_file
  diff_paths_file="$(mktemp)"
  if ! git -C "${REPO_DIR}" diff -z --no-renames --name-only "${from_sha}" "${to_sha}" > "${diff_paths_file}"; then
    rm -f "${diff_paths_file}"
    echo "ERROR: failed to compute git diff between ${from_sha} and ${to_sha} (fail-closed)" >&2
    return 1
  fi

  local changed_path base_name dep_key old_dep_rev new_dep_rev
  while IFS= read -r -d '' changed_path; do
    [[ -n "${changed_path}" ]] || continue
    # Any path under .github/workflows/* requires workflows:write on GITHUB_TOKEN when creating tags
    # across workflow diffs, regardless of filename (must run before test-file exclusions).
    case "${changed_path}" in
      .github/workflows/*)
        BLOCKED_CHANGES+=("${changed_path}")
        continue
        ;;
    esac
    base_name="${changed_path##*/}"
    case "${base_name}" in
      *.test.mjs|test_*.py|*_test.pion|*_test.py|*_test.cc|*_test.c|*_test.m|*_test.mm|*_test.cpp|*_test.h|*_test.sh|*_test.inc|*_test.cc.in)
        continue
        ;;
    esac
    case "${changed_path}" in
      .github/scripts/verify-reuse-run-sha.sh|\
      .github/scripts/fetch-prebuilt-pion.sh|\
      .github/scripts/browser_desktops.py|\
      .github/scripts/ensure-win-unzip.sh|\
      .github/actions/setup-linux-pion|\
      .github/actions/setup-linux-pion/*|\
      .github/actions/setup-macos-pion|\
      .github/actions/setup-macos-pion/*|\
      .github/actions/setup-win-pion|\
      .github/actions/setup-win-pion/*|\
      .github/actions/setup-invar-deps|\
      .github/actions/setup-invar-deps/*|\
      engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h|\
      engine/overlay/chrome/browser/ui/zan/zan_remote_api.h|\
      engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h|\
      engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h|\
      engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h|\
      engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h|\
      engine/scripts/sync-engine.mjs|\
      engine/scripts/engine-build-id.mjs|\
      engine/scripts/gen-args.mjs|\
      engine/scripts/engine-drift.mjs|\
      scripts/release/check-changelog-drift.mjs|\
      scripts/release/check-chromium-channel.mjs|\
      scripts/release/verify-extended-smoke-gate.mjs|\
      scripts/release/publish-r2-release.mjs|\
      scripts/release/r2-state.mjs|\
      scripts/release/r2-s3.mjs|\
      scripts/release/win-pion-build.mjs|\
      scripts/release/package-*.mjs|\
      scripts/release/sign-win.mjs|\
      scripts/release/win-signing-gate.mjs|\
      scripts/release/notary-mac.mjs|\
      scripts/release/provision-profile-mac.mjs|\
      scripts/release/configure-afk-signing.sh|\
      scripts/release/native-host-check.mjs|\
      scripts/release/version-metadata.mjs|\
      scripts/release/mac-symbols.mjs|\
      scripts/release/upload-symbols.mjs|\
      scripts/release/size-gate.mjs|\
      scripts/release/win-pion-env.ps1|\
      scripts/release/pionc-resolve.mjs|\
      scripts/release/zan-launcher-mac.c|\
      scripts/release/entitlements-mac*.plist|\
      scripts/release/Assets.car|\
      scripts/release/zan.icns|\
      scripts/release/zan.ico|\
      scripts/release/Zan.icon/*|\
      scripts/release/win-icon/*|\
      scripts/release/generate-mac-icon.swift|\
      scripts/release/generate-win-icon.py|\
      updater/*|\
      ui/packages/*|\
      ui/native/*|\
      ui/scripts/build-mac-gpu.sh|\
      ui/scripts/build-mac-remote.sh|\
      ui/scripts/build-win-gpu.py|\
      ui/scripts/build-win-remote.py|\
      ui/scripts/remote-cc|\
      ui/scripts/remote-cc/*|\
      ui/scripts/cpp_host_harness.py|\
      ui/scripts/win_subprocess.py|\
      ui/scripts/fetch-deps.sh|\
      ui/scripts/deps-icons.sh|\
      ui/scripts/gen_icon_pack.py|\
      ui/scripts/icon_map.txt|\
      ui/scripts/icon_pack_empty/*|\
      ui/scripts/icon_pack_invar_icons/*|\
      ui/scripts/verify-native-ui.sh|\
      installer/*|\
      CHANGELOG.md|\
      site/public/changelog/*)
        BLOCKED_CHANGES+=("${changed_path}")
        ;;
      ui/deps.env)
        for dep_key in PION_REV INVAR_REV; do
          if ! old_dep_rev="$(extract_env_var "${from_sha}" "${changed_path}" "${dep_key}")"; then
            rm -f "${diff_paths_file}"
            exit 1
          fi
          if ! new_dep_rev="$(extract_env_var "${to_sha}" "${changed_path}" "${dep_key}")"; then
            rm -f "${diff_paths_file}"
            exit 1
          fi
          if [[ "${old_dep_rev}" != "${new_dep_rev}" ]]; then
            BLOCKED_CHANGES+=("${changed_path}:${dep_key}(${old_dep_rev:-missing}->${new_dep_rev:-missing})")
          fi
        done
        ;;
    esac
  done < "${diff_paths_file}"
  rm -f "${diff_paths_file}"
  return 0
}

if [[ "${1:-}" == "--verify-zip-digest" ]]; then
  if [[ "$#" -ne 5 ]]; then
    echo "ERROR: usage: $0 --verify-zip-digest <art_name> <art_id> <art_digest> <zip_path>" >&2
    exit 1
  fi
  art_name="$2"
  art_id="$3"
  art_digest="$4"
  zip_path="$5"
  if [[ ! "${art_digest}" =~ ^sha256:[0-9a-f]{64}$ ]]; then
    echo "ERROR: artifact '${art_name}' (id=${art_id}) missing or unsupported zip digest '${art_digest}' (expected sha256:<64hex>)" >&2
    exit 1
  fi
  if [[ ! -f "${zip_path}" ]]; then
    echo "ERROR: artifact '${art_name}' (id=${art_id}) zip not found at '${zip_path}'" >&2
    exit 1
  fi
  want_hex="${art_digest#sha256:}"
  if command -v sha256sum >/dev/null 2>&1; then
    got_hex="$(sha256sum "${zip_path}" | awk '{print $1}')"
  else
    got_hex="$(shasum -a 256 "${zip_path}" | awk '{print $1}')"
  fi
  if [[ "${got_hex}" != "${want_hex}" ]]; then
    echo "ERROR: artifact '${art_name}' (id=${art_id}) zip digest mismatch: got ${got_hex}, want ${want_hex}" >&2
    exit 1
  fi
  exit 0
fi

if [[ "${1:-}" == "--check-merge-window" ]]; then
  if [[ "$#" -ne 3 ]]; then
    echo "ERROR: usage: $0 --check-merge-window <lock_spec> <target_sha>" >&2
    exit 1
  fi
  REPO_DIR="${REPO_DIR:-.}"
  raw_lock_spec="$2"
  target_sha="$3"

  # Trim leading/trailing whitespace.
  lock_spec="${raw_lock_spec#"${raw_lock_spec%%[![:space:]]*}"}"
  lock_spec="${lock_spec%"${lock_spec##*[![:space:]]}"}"
  if [[ -z "${lock_spec}" ]]; then
    exit 0
  fi

  lock_re='^v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?@[0-9a-f]{40}$'
  if [[ "${lock_spec}" == *$'\n'* ]] || [[ ! "${lock_spec}" =~ ${lock_re} ]]; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK has malformed value '${lock_spec}' (expected <version>@<40-char-lowercase-hex-sha>, e.g. v0.6.5@<sha>; fail-closed)" >&2
    exit 1
  fi

  lock_version="${lock_spec%@*}"
  candidate_sha="${lock_spec##*@}"

  if [[ ! "${target_sha}" =~ ^[0-9a-f]{40}$ ]]; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK (${lock_version}@${candidate_sha}): invalid target_sha '${target_sha}' (fail-closed)" >&2
    exit 1
  fi
  if ! git -C "${REPO_DIR}" cat-file -e "${target_sha}^{commit}" 2>/dev/null; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK (${lock_version}@${candidate_sha}): target commit ${target_sha} is not reachable in this repository (fail-closed)" >&2
    exit 1
  fi
  if ! git -C "${REPO_DIR}" cat-file -e "${candidate_sha}^{commit}" 2>/dev/null; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK (${lock_version}@${candidate_sha}): candidate commit ${candidate_sha} is not reachable in this repository (fail-closed)" >&2
    exit 1
  fi
  if [[ "${candidate_sha}" == "${target_sha}" ]]; then
    exit 0
  fi
  if ! git -C "${REPO_DIR}" merge-base --is-ancestor "${candidate_sha}" "${target_sha}" 2>/dev/null; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK (${lock_version}@${candidate_sha}): candidate commit ${candidate_sha} is not an ancestor of target ${target_sha} (fail-closed)" >&2
    exit 1
  fi

  collect_blocked_release_surface_changes "${candidate_sha}" "${target_sha}"
  blocked_count="${BLOCKED_CHANGES[@]+${#BLOCKED_CHANGES[@]}}"
  if [[ "${blocked_count:-0}" -gt 0 ]]; then
    echo "ERROR: ZAN_RELEASE_PUBLISH_LOCK active for ${lock_version} (candidate ${candidate_sha}): refusing merge_group ${target_sha} because release execution surface changed since candidate: ${BLOCKED_CHANGES[*]+"${BLOCKED_CHANGES[*]}"}" >&2
    exit 1
  fi
  exit 0
fi

RUN_SHA="${RUN_SHA:-}"
TARGET_SHA="${TARGET_SHA:-}"
TAG="${TAG:-}"
WORKFLOW_REF="${WORKFLOW_REF:-}"
TRUSTED_MAIN_REF="${TRUSTED_MAIN_REF:-refs/remotes/origin/main}"
REUSE_RUN_ID="${REUSE_RUN_ID:-unknown}"
REPO_DIR="${REPO_DIR:-.}"
MANIFEST_OUT="${MANIFEST_OUT:-}"

if [[ ! "${RUN_SHA}" =~ ^[0-9a-f]{40}$ ]]; then
  echo "ERROR: run ${REUSE_RUN_ID} has invalid head_sha '${RUN_SHA}'" >&2
  exit 1
fi
if [[ ! "${TARGET_SHA}" =~ ^[0-9a-f]{40}$ ]]; then
  echo "ERROR: invalid TARGET_SHA '${TARGET_SHA}'" >&2
  exit 1
fi
if [[ -z "${TAG}" ]]; then
  echo "ERROR: TAG is required" >&2
  exit 1
fi

if ! git -C "${REPO_DIR}" cat-file -e "${TARGET_SHA}^{commit}" 2>/dev/null; then
  echo "ERROR: workflow sha ${TARGET_SHA} is not a reachable commit" >&2
  exit 1
fi

if ! git -C "${REPO_DIR}" cat-file -e "${RUN_SHA}^{commit}" 2>/dev/null; then
  git -C "${REPO_DIR}" fetch --no-tags origin "${RUN_SHA}" >/dev/null 2>&1 || true
  if ! git -C "${REPO_DIR}" cat-file -e "${RUN_SHA}^{commit}" 2>/dev/null; then
    echo "ERROR: run ${REUSE_RUN_ID} headSha ${RUN_SHA} is not a reachable commit in this repository" >&2
    exit 1
  fi
fi

if git -C "${REPO_DIR}" rev-parse -q --verify "refs/tags/${TAG}" >/dev/null 2>&1; then
  TAG_SHA="$(git -C "${REPO_DIR}" rev-parse "refs/tags/${TAG}^{commit}")"
  if [[ "${RUN_SHA}" != "${TAG_SHA}" ]]; then
    echo "ERROR: run ${REUSE_RUN_ID} headSha ${RUN_SHA} does not match existing tag ${TAG} (${TAG_SHA})" >&2
    exit 1
  fi
else
  if [[ "${WORKFLOW_REF}" != "refs/heads/main" ]]; then
    echo "ERROR: refusing to create new tag ${TAG} from reuse_run_id on non-main ref '${WORKFLOW_REF}' (expected refs/heads/main)" >&2
    exit 1
  fi
  if ! MAIN_SHA="$(git -C "${REPO_DIR}" rev-parse -q --verify "${TRUSTED_MAIN_REF}^{commit}" 2>/dev/null)"; then
    echo "ERROR: trusted main ref '${TRUSTED_MAIN_REF}' is not reachable in this repository" >&2
    exit 1
  fi
  if ! git -C "${REPO_DIR}" merge-base --is-ancestor "${RUN_SHA}" "${TARGET_SHA}"; then
    echo "ERROR: run ${REUSE_RUN_ID} headSha ${RUN_SHA} is not an ancestor of workflow sha ${TARGET_SHA} and tag ${TAG} does not exist" >&2
    exit 1
  fi
  if ! git -C "${REPO_DIR}" merge-base --is-ancestor "${RUN_SHA}" "${MAIN_SHA}"; then
    echo "ERROR: run ${REUSE_RUN_ID} headSha ${RUN_SHA} is not an ancestor of trusted main (${TRUSTED_MAIN_REF}=${MAIN_SHA}) and tag ${TAG} does not exist" >&2
    exit 1
  fi
fi

# Fail-closed check: refuse reusing artifacts from RUN_SHA if critical release execution
# surfaces changed between RUN_SHA and TARGET_SHA (HEAD).
if [[ "${RUN_SHA}" != "${TARGET_SHA}" ]]; then
  collect_blocked_release_surface_changes "${RUN_SHA}" "${TARGET_SHA}"

  BLOCKED_COUNT="${BLOCKED_CHANGES[@]+${#BLOCKED_CHANGES[@]}}"
  if [[ "${BLOCKED_COUNT:-0}" -gt 0 ]]; then
    echo "ERROR: refusing to reuse run ${REUSE_RUN_ID} (${RUN_SHA}) from TARGET_SHA (${TARGET_SHA}): release execution surface changed between RUN_SHA and HEAD: ${BLOCKED_CHANGES[*]+"${BLOCKED_CHANGES[*]}"}" >&2
    exit 1
  fi
fi

MANIFEST_JSON="$(git -C "${REPO_DIR}" show "${RUN_SHA}:engine-manifest.json")" || {
  echo "ERROR: failed to read ${RUN_SHA}:engine-manifest.json" >&2
  exit 1
}

PARSED="$(printf '%s' "${MANIFEST_JSON}" | node -e '
  const fs = require("node:fs");
  const m = JSON.parse(fs.readFileSync(0, "utf8"));
  if (!m || typeof m.appVersion !== "string" || !m.appVersion.trim()) {
    console.error("ERROR: missing appVersion in reused engine-manifest.json");
    process.exit(1);
  }
  if (typeof m.engineVersion !== "string" || !m.engineVersion.trim()) {
    console.error("ERROR: missing engineVersion in reused engine-manifest.json");
    process.exit(1);
  }
  console.log(m.appVersion.trim());
  console.log(m.engineVersion.trim());
')"
APP_VER="$(printf '%s\n' "${PARSED}" | sed -n '1p')"
ENGINE_VER="$(printf '%s\n' "${PARSED}" | sed -n '2p')"

if [[ -n "${MANIFEST_OUT}" ]]; then
  mkdir -p "$(dirname -- "${MANIFEST_OUT}")"
  printf '%s\n' "${MANIFEST_JSON}" > "${MANIFEST_OUT}"
fi

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  {
    echo "artifact_sha=${RUN_SHA}"
    echo "app_version=${APP_VER}"
    echo "engine_version=${ENGINE_VER}"
  } >> "${GITHUB_OUTPUT}"
else
  echo "artifact_sha=${RUN_SHA}"
  echo "app_version=${APP_VER}"
  echo "engine_version=${ENGINE_VER}"
fi
