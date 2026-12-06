#!/usr/bin/env bash
set -euo pipefail

# Configure AFK-surf macOS Developer ID signing & notarization on self-hosted Mac Studio runners.
# Usage: KEYCHAIN_PASSWORD_AFK=... [ZAN_MACOS_KEYCHAIN=...] bash scripts/release/configure-afk-signing.sh

KEYCHAIN_PASSWORD="${KEYCHAIN_PASSWORD_AFK:-}"
if [[ -z "$KEYCHAIN_PASSWORD" ]]; then
  echo "KEYCHAIN_PASSWORD_AFK is not set; skipping Developer ID signing (will sign ad-hoc)."
  exit 0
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
  echo "AFK Developer ID keychain not found (set ZAN_MACOS_KEYCHAIN); falling back to ad-hoc signing." >&2
  exit 0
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

if [[ -z "$CODE_SIGNING_IDENTITY_HASH" ]]; then
  echo "Cannot find Developer ID Application identity in $KEYCHAIN_DB" >&2
  exit 1
fi

export_env() {
  if [[ -n "${GITHUB_ENV:-}" ]]; then
    echo "$1=$2" >> "$GITHUB_ENV"
  fi
  echo "Configured $1"
}

export_env "ZAN_MACOS_SIGN" "1"
export_env "ZAN_MACOS_KEYCHAIN" "$KEYCHAIN_DB"
export_env "ZAN_MACOS_SIGN_IDENTITY" "$CODE_SIGNING_IDENTITY_HASH"
if [[ -n "$CODE_SIGNING_TEAM" ]]; then
  export_env "ZAN_MACOS_TEAM_ID" "$CODE_SIGNING_TEAM"
fi

if [[ "${ZAN_MACOS_SIGN_ONLY:-}" == "1" ]]; then
  exit 0
fi

NOTARIZE_PROFILE=$(
  security dump-keychain -r "$KEYCHAIN_DB" |
    strings |
    grep "com.apple.gke.notary.tool.saved-creds" |
    head -n 1 |
    awk -F. '{print $NF}' |
    tr -d '"' || true
)

if [[ -n "$NOTARIZE_PROFILE" ]]; then
  if xcrun notarytool history \
    --keychain-profile "$NOTARIZE_PROFILE" \
    --keychain "$KEYCHAIN_DB" \
    --output-format json >/dev/null 2>&1; then
    export_env "ZAN_MACOS_NOTARIZE" "1"
    export_env "ZAN_MACOS_NOTARY_PROFILE" "$NOTARIZE_PROFILE"
  else
    echo "::warning::Notarytool auth failed for profile $NOTARIZE_PROFILE; proceeding with Developer ID signing without notarization."
  fi
fi
