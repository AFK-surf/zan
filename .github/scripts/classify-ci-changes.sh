#!/usr/bin/env bash
# Classify changed repository paths for .github/workflows/ci.yml.
#
# Inputs (via environment variables):
#   EVENT_NAME       GitHub event name (defaults to $GITHUB_EVENT_NAME)
#   PR_BASE_SHA      pull_request.base.sha
#   PUSH_BEFORE_SHA  push event before SHA
#   HEAD_SHA         commit SHA being tested (defaults to ${GITHUB_SHA:-HEAD})
#   REPO_DIR         git repository root (defaults to ".")
#   GITHUB_OUTPUT    if set, outputs are appended here; otherwise printed to stdout
set -euo pipefail

EVENT_NAME="${EVENT_NAME:-${GITHUB_EVENT_NAME:-}}"
PR_BASE_SHA="${PR_BASE_SHA:-}"
PUSH_BEFORE_SHA="${PUSH_BEFORE_SHA:-}"
HEAD_SHA="${HEAD_SHA:-${GITHUB_SHA:-HEAD}}"
REPO_DIR="${REPO_DIR:-.}"
ZERO_SHA="0000000000000000000000000000000000000000"

emit_outputs() {
  local updater="$1"
  local installer="$2"
  local ui_mac="$3"
  local ui_win="$4"
  local browser="$5"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    {
      echo "updater=${updater}"
      echo "installer=${installer}"
      echo "ui_mac=${ui_mac}"
      echo "ui_win=${ui_win}"
      echo "browser=${browser}"
    } >> "$GITHUB_OUTPUT"
  else
    echo "updater=${updater}"
    echo "installer=${installer}"
    echo "ui_mac=${ui_mac}"
    echo "ui_win=${ui_win}"
    echo "browser=${browser}"
  fi
}

fallback_all_true() {
  local reason="$1"
  echo "Fallback to full CI matrix: ${reason}" >&2
  emit_outputs true true true true true
  exit 0
}

BASE_SHA=""
case "${EVENT_NAME}" in
  pull_request)
    BASE_SHA="${PR_BASE_SHA}"
    ;;
  push)
    BASE_SHA="${PUSH_BEFORE_SHA}"
    ;;
  *)
    fallback_all_true "event '${EVENT_NAME}' has no diff base"
    ;;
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

CHANGED="$(git -C "${REPO_DIR}" diff --no-renames --name-only "${BASE_SHA}" "${HEAD_SHA}")"
echo "Changed files (${EVENT_NAME} ${BASE_SHA:0:12}..${HEAD_SHA:0:12}):" >&2
if [[ -n "${CHANGED}" ]]; then
  printf '%s\n' "${CHANGED}" >&2
else
  echo "(none)" >&2
fi

BROWSER_RE='^(engine-manifest\.json|engine/scripts/e2e-|ui/packages/(zan_shell|shell_ui)/|ui/scripts/real_browser/|\.github/(actions/real-browser/|workflows/(ci|release)\.yml))'
UPDATER_RE='^(updater/|installer/|engine/scripts/|engine/overlay/|scripts/release/|\.github/workflows/ci\.yml|\.github/scripts/(test-)?(ensure-win-unzip|ci-prune-caches|classify-ci-changes)\.sh)'
INSTALLER_RE='^(installer/|ui/deps\.env|updater/internal/installer/|updater/cmd/zan-setup|updater/cmd/zan-launcher|updater/internal/platform/apply_windows\.go|scripts/release/package-win-sfx\.mjs|\.github/workflows/ci\.yml|\.github/scripts/(test-)?(ensure-win-unzip|ci-prune-caches)\.sh)'
UI_COMMON_RE='^(ui/|engine-manifest\.json|engine/scripts/(sync-engine\.mjs|e2e-)|\.github/workflows/release\.yml|\.github/actions/real-browser/|engine/overlay/|\.github/workflows/ci\.yml|\.github/scripts/(test-)?ci-prune-caches\.sh)'
UI_WIN_ONLY_RE='^(engine/overlay/.*_win\.(cc|h)|engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy\.h|engine/overlay/chrome/app/theme/chromium/win/|\.github/scripts/(test-)?ensure-win-unzip\.sh)$'

browser=false
updater=false
installer=false
ui_mac=false
ui_win=false

if printf '%s\n' "${CHANGED}" | grep -qE "${BROWSER_RE}"; then
  browser=true
fi
if printf '%s\n' "${CHANGED}" | grep -qE "${UPDATER_RE}"; then
  updater=true
fi
if printf '%s\n' "${CHANGED}" | grep -qE "${INSTALLER_RE}"; then
  installer=true
fi
if printf '%s\n' "${CHANGED}" | grep -qE "${UI_COMMON_RE}" || printf '%s\n' "${CHANGED}" | grep -qE "${UI_WIN_ONLY_RE}"; then
  ui_win=true
fi
NON_WIN_CHANGED="$(printf '%s\n' "${CHANGED}" | grep -vE "${UI_WIN_ONLY_RE}" || true)"
if printf '%s\n' "${NON_WIN_CHANGED}" | grep -qE "${UI_COMMON_RE}"; then
  ui_mac=true
fi

emit_outputs "${updater}" "${installer}" "${ui_mac}" "${ui_win}" "${browser}"
