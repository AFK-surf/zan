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

CHANGED_FILE="$(mktemp)"
trap 'rm -f "${CHANGED_FILE}"' EXIT

emit_outputs() {
  local updater="$1"
  local installer="$2"
  local ui="$3"
  local browser="$4"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    {
      echo "updater=${updater}"
      echo "installer=${installer}"
      echo "ui=${ui}"
      echo "browser=${browser}"
    } >> "$GITHUB_OUTPUT"
  else
    echo "updater=${updater}"
    echo "installer=${installer}"
    echo "ui=${ui}"
    echo "browser=${browser}"
  fi
}

fallback_all_true() {
  local reason="$1"
  echo "Fallback to full CI matrix: ${reason}" >&2
  emit_outputs true true true true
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

git -C "${REPO_DIR}" -c core.quotepath=false diff --no-renames --name-only -z "${BASE_SHA}" "${HEAD_SHA}" > "${CHANGED_FILE}"

echo "Changed files (${EVENT_NAME} ${BASE_SHA:0:12}..${HEAD_SHA:0:12}):" >&2
RESULT="$(python3 - "${CHANGED_FILE}" <<'PY'
import pathlib, re, sys

raw = pathlib.Path(sys.argv[1]).read_bytes()
paths = [p.decode("utf-8", "replace") for p in raw.split(b"\0") if p]

if paths:
    for p in paths:
        sys.stderr.write(p + "\n")
else:
    sys.stderr.write("(none)\n")

BROWSER_RE = re.compile(
    r"^(engine-manifest\.json|engine/scripts/(sync-engine\.mjs|e2e-)|ui/deps\.env|ui/scripts/fetch-deps\.sh|ui/packages/(zan_shell|shell_ui)/|ui/scripts/real_browser/|\.github/(actions/real-browser/|workflows/(ci|release)\.yml))"
)
UPDATER_RE = re.compile(
    r"^(updater/|installer/|engine/scripts/|engine/overlay/|scripts/release/|\.github/workflows/ci\.yml|\.github/scripts/(test-)?(ensure-win-unzip|ci-prune-caches|classify-ci-changes)\.sh)"
)
INSTALLER_RE = re.compile(
    r"^(installer/|ui/deps\.env|updater/go\.(mod|sum)|updater/internal/|updater/cmd/(zan-setup|zan-setup-pack|zan-launcher|zan-release-tool)/|scripts/release/(package-win-sfx\.mjs|win-go-build\.mjs|zan\.ico)|engine/overlay/chrome/app/theme/chromium/win/|\.github/workflows/ci\.yml|\.github/scripts/(test-)?(ensure-win-unzip|ci-prune-caches)\.sh)"
)
UI_RE = re.compile(
    r"^(ui/|engine-manifest\.json|engine/scripts/(sync-engine\.mjs|e2e-)|\.github/workflows/release\.yml|\.github/actions/real-browser/|engine/overlay/|\.github/workflows/ci\.yml|\.github/scripts/(test-)?(ensure-win-unzip|ci-prune-caches)\.sh)"
)

updater = any(UPDATER_RE.search(p) for p in paths)
installer = any(INSTALLER_RE.search(p) for p in paths)
ui = any(UI_RE.search(p) for p in paths)
browser = any(BROWSER_RE.search(p) for p in paths)

print("true" if updater else "false",
      "true" if installer else "false",
      "true" if ui else "false",
      "true" if browser else "false")
PY
)"

read -r updater installer ui browser <<< "${RESULT}"
emit_outputs "${updater}" "${installer}" "${ui}" "${browser}"
