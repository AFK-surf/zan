#!/usr/bin/env bash
set -euo pipefail

# Configure AFK-surf macOS Developer ID signing & notarization.
# Works both in GitHub Actions (writes to $GITHUB_ENV) and locally (via `source scripts/release/configure-afk-signing.sh`).
# Set ZAN_REQUIRE_SIGNING=1 / ZAN_REQUIRE_NOTARIZATION=1 to fail hard if credentials are missing.

REQUIRE_SIGNING="${ZAN_REQUIRE_SIGNING:-0}"
REQUIRE_NOTARIZATION="${ZAN_REQUIRE_NOTARIZATION:-0}"
KEYCHAIN_PASSWORD="${KEYCHAIN_PASSWORD_AFK:-}"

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
if [[ -z "$KEYCHAIN_DB" ]]; then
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
  fail_or_skip "AFK Developer ID keychain not found (set ZAN_MACOS_KEYCHAIN)" "$REQUIRE_SIGNING"
  return 0 2>/dev/null || exit 0
fi

KEYCHAIN_DB=$(realpath "$KEYCHAIN_DB")
security unlock-keychain -p "$KEYCHAIN_PASSWORD" "$KEYCHAIN_DB"

CURRENT_KEYCHAINS=$(security list-keychains -d user | sed 's/"//g' | tr '\n' ' ')
security list-keychains -d user -s "$KEYCHAIN_DB" $CURRENT_KEYCHAINS
security set-keychain-settings -t 3600 -l "$KEYCHAIN_DB"

CODE_SIGNING_CONTENTS=$(security find-identity -v -p codesigning "$KEYCHAIN_DB")
DEVELOPER_ID_LINE=$(echo "$CODE_SIGNING_CONTENTS" | grep "Developer ID Application" | head -n 1 || true)
CODE_SIGNING_IDENTITY_HASH=$(echo "$DEVELOPER_ID_LINE" | awk '{print $2}')
CODE_SIGNING_TEAM=$(echo "$DEVELOPER_ID_LINE" | sed 's/.*(\(.*\)).*/\1/')

if [[ -z "$CODE_SIGNING_IDENTITY_HASH" || -z "$CODE_SIGNING_TEAM" ]]; then
  echo "ERROR: Cannot find Developer ID Application identity / Team ID in $KEYCHAIN_DB" >&2
  return 1 2>/dev/null || exit 1
fi

export_var() {
  export "$1=$2"
  if [[ -n "${GITHUB_ENV:-}" ]]; then
    echo "$1=$2" >> "$GITHUB_ENV"
  fi
  echo "Configured $1"
}

export_var "ZAN_MACOS_SIGN" "1"
export_var "ZAN_MACOS_KEYCHAIN" "$KEYCHAIN_DB"
export_var "ZAN_MACOS_SIGN_IDENTITY" "$CODE_SIGNING_IDENTITY_HASH"
export_var "ZAN_MACOS_TEAM_ID" "$CODE_SIGNING_TEAM"

if [[ "${ZAN_MACOS_SIGN_ONLY:-}" == "1" ]]; then
  return 0 2>/dev/null || exit 0
fi

NOTARIZE_PROFILE=$(
  security dump-keychain -r "$KEYCHAIN_DB" |
    strings |
    grep "com.apple.gke.notary.tool.saved-creds" |
    head -n 1 |
    awk -F. '{print $NF}' |
    tr -d '"' || true
)

if [[ -z "$NOTARIZE_PROFILE" ]]; then
  fail_or_skip "Notarytool keychain profile not found in $KEYCHAIN_DB" "$REQUIRE_NOTARIZATION"
  return 0 2>/dev/null || exit 0
fi

if ! xcrun notarytool history \
  --keychain-profile "$NOTARIZE_PROFILE" \
  --keychain "$KEYCHAIN_DB" \
  --output-format json >/dev/null 2>&1; then
  fail_or_skip "Notarytool auth failed for profile $NOTARIZE_PROFILE" "$REQUIRE_NOTARIZATION"
  return 0 2>/dev/null || exit 0
fi

export_var "ZAN_MACOS_NOTARIZE" "1"
export_var "ZAN_MACOS_NOTARY_PROFILE" "$NOTARIZE_PROFILE"
