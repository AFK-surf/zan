#!/usr/bin/env bash
set -euo pipefail

# Configure AFK AI's macOS Developer ID signing & notarization keychain.
# Reuses the same Actions secrets as AFK-surf/farview:
#   MACOS_DEVELOPER_ID_KEYCHAIN_B64_1 + MACOS_DEVELOPER_ID_KEYCHAIN_B64_2 + KEYCHAIN_PASSWORD_AFK
#
# Subcommands:
#   bash scripts/release/configure-afk-signing.sh [import]   import/unlock keychain & write $GITHUB_ENV
#   bash scripts/release/configure-afk-signing.sh cleanup    restore keychain search list & delete temp CI keychain

ACTION="${1:-import}"
EXPECTED_TEAM_ID="${ZAN_MACOS_EXPECTED_TEAM_ID:-D9AAN3VJK8}"
DEFAULT_NOTARY_PROFILE="${ZAN_MACOS_NOTARY_PROFILE:-AFK-Developer-ID-Keychain}"
CI_KEYCHAIN_DEFAULT="${RUNNER_TEMP:-${TMPDIR:-/tmp}}/zan-signing.keychain-db"

if [[ "$ACTION" == "cleanup" ]]; then
  KC="${ZAN_MACOS_KEYCHAIN:-$CI_KEYCHAIN_DEFAULT}"
  if [[ -f "${KC}.previous" ]]; then
    PREV_KEYCHAINS=()
    while IFS= read -r line; do
      [[ -n "$line" ]] && PREV_KEYCHAINS+=("$line")
    done < "${KC}.previous"
    if [[ ${#PREV_KEYCHAINS[@]} -gt 0 ]]; then
      security list-keychains -d user -s "${PREV_KEYCHAINS[@]}" || true
    fi
    rm -f "${KC}.previous"
  fi
  # Only delete our temporary CI keychain file, never a persistent local keychain.
  if [[ "$KC" == "$CI_KEYCHAIN_DEFAULT" || "$KC" == *"/zan-signing.keychain-db" ]]; then
    security delete-keychain "$KC" 2>/dev/null || rm -f "$KC"
  fi
  exit 0
fi

if [[ "$ACTION" != "import" ]]; then
  echo "Usage: $0 [import|cleanup]" >&2
  exit 2
fi

REQUIRE_SIGNING="${ZAN_REQUIRE_SIGNING:-0}"
REQUIRE_NOTARIZATION="${ZAN_REQUIRE_NOTARIZATION:-0}"
KEYCHAIN_PASSWORD="${KEYCHAIN_PASSWORD_AFK:-}"
KC_B64_1="${MACOS_DEVELOPER_ID_KEYCHAIN_B64_1:-}"
KC_B64_2="${MACOS_DEVELOPER_ID_KEYCHAIN_B64_2:-}"

fail_or_skip() {
  local msg="$1"
  local required="$2"
  if [[ "$required" == "1" ]]; then
    echo "ERROR: $msg" >&2
    return 1
  fi
  echo "$msg (skipping; falling back to ad-hoc signing)." >&2
  return 0
}

if [[ -z "$KEYCHAIN_PASSWORD" ]]; then
  fail_or_skip "KEYCHAIN_PASSWORD_AFK is not set" "$REQUIRE_SIGNING"
  return 0 2>/dev/null || exit 0
fi

KEYCHAIN_DB="${ZAN_MACOS_KEYCHAIN:-}"
IS_TEMP_CI_KEYCHAIN=0

if [[ -n "$KC_B64_1" && -n "$KC_B64_2" ]]; then
  KEYCHAIN_DB="$CI_KEYCHAIN_DEFAULT"
  IS_TEMP_CI_KEYCHAIN=1
  rm -f "$KEYCHAIN_DB" "${KEYCHAIN_DB}.previous"
  printf '%s%s' "$KC_B64_1" "$KC_B64_2" | tr -d ' \n\r' | base64 -D > "$KEYCHAIN_DB"
  chmod 600 "$KEYCHAIN_DB"
elif [[ -z "$KEYCHAIN_DB" ]]; then
  for candidate in \
    "$HOME/Library/Keychains/AFK-Developer-ID-Keychain.keychain-db" \
    "$HOME/Library/Keychains/AFK-Developer-ID-Keychain.keychain" \
    "/Users/admin/Library/Keychains/AFK-Developer-ID-Keychain.keychain" \
    "$PWD/build/Keychain/AFK-Developer-ID-Keychain.keychain"; do
    if [[ -f "$candidate" ]]; then
      KEYCHAIN_DB="$candidate"
      break
    fi
  done
fi

if [[ -z "$KEYCHAIN_DB" || ! -f "$KEYCHAIN_DB" ]]; then
  fail_or_skip "AFK Developer ID keychain not found (set MACOS_DEVELOPER_ID_KEYCHAIN_B64_1/_2 or ZAN_MACOS_KEYCHAIN)" "$REQUIRE_SIGNING"
  return 0 2>/dev/null || exit 0
fi

KEYCHAIN_DB=$(realpath "$KEYCHAIN_DB")
security unlock-keychain -p "$KEYCHAIN_PASSWORD" "$KEYCHAIN_DB"
security set-keychain-settings -lut 7200 "$KEYCHAIN_DB"

PREV_KEYCHAINS=()
while IFS= read -r line; do
  line="${line#"${line%%[![:space:]]*}"}"
  line="${line//\"/}"
  [[ -n "$line" ]] && PREV_KEYCHAINS+=("$line")
done < <(security list-keychains -d user)

if [[ "$IS_TEMP_CI_KEYCHAIN" == "1" ]]; then
  if [[ ${#PREV_KEYCHAINS[@]} -gt 0 ]]; then
    printf '%s\n' "${PREV_KEYCHAINS[@]}" > "${KEYCHAIN_DB}.previous"
  else
    : > "${KEYCHAIN_DB}.previous"
  fi
fi
if [[ ${#PREV_KEYCHAINS[@]} -gt 0 ]]; then
  security list-keychains -d user -s "$KEYCHAIN_DB" "${PREV_KEYCHAINS[@]}"
else
  security list-keychains -d user -s "$KEYCHAIN_DB"
fi

SIGN_IDENTITY=$(
  security find-identity -v -p codesigning "$KEYCHAIN_DB" |
    sed -n "s/.*\"\(Developer ID Application: .*($EXPECTED_TEAM_ID)\)\".*/\1/p" |
    head -n 1 || true
)

if [[ -z "$SIGN_IDENTITY" ]]; then
  echo "ERROR: No 'Developer ID Application' identity for Team ID ${EXPECTED_TEAM_ID} in ${KEYCHAIN_DB}" >&2
  return 1 2>/dev/null || exit 1
fi

export_var() {
  export "$1=$2"
  if [[ -n "${GITHUB_ENV:-}" ]]; then
    echo "$1=$2" >> "$GITHUB_ENV"
  fi
  echo "Configured $1"
}

echo "Signing with: $SIGN_IDENTITY"
export_var "ZAN_MACOS_SIGN" "1"
export_var "ZAN_MACOS_KEYCHAIN" "$KEYCHAIN_DB"
export_var "ZAN_MACOS_SIGN_IDENTITY" "$SIGN_IDENTITY"
export_var "ZAN_MACOS_TEAM_ID" "$EXPECTED_TEAM_ID"

if [[ "${ZAN_MACOS_SIGN_ONLY:-}" == "1" ]]; then
  return 0 2>/dev/null || exit 0
fi

NOTARIZE_PROFILE="$DEFAULT_NOTARY_PROFILE"
if ! security dump-keychain -r "$KEYCHAIN_DB" | strings | grep -q "com.apple.gke.notary.tool.saved-creds.${NOTARIZE_PROFILE}"; then
  DETECTED_PROFILE=$(
    security dump-keychain -r "$KEYCHAIN_DB" |
      strings |
      grep "com.apple.gke.notary.tool.saved-creds" |
      head -n 1 |
      awk -F. '{print $NF}' |
      tr -d '"' || true
  )
  NOTARIZE_PROFILE="$DETECTED_PROFILE"
fi

if [[ -z "$NOTARIZE_PROFILE" ]]; then
  fail_or_skip "Notarytool keychain profile not found in $KEYCHAIN_DB" "$REQUIRE_NOTARIZATION"
  return 0 2>/dev/null || exit 0
fi

export_var "ZAN_MACOS_NOTARIZE" "1"
export_var "ZAN_MACOS_NOTARY_PROFILE" "$NOTARIZE_PROFILE"
