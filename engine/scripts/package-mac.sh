#!/usr/bin/env bash
set -euo pipefail

if [ $# -lt 2 ]; then
  echo "Usage: $0 <path-to-Chromium.app> <output-dir> [chromium-version]" >&2
  exit 1
fi

APP_SRC="$1"
OUT_DIR="$2"
ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
VERSION="${3:-$(tr -d '[:space:]' < "$ROOT_DIR/engine/VERSION")}"
APP_NAME="$(basename "$APP_SRC")"

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/zan-mac-pack.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

ditto "$APP_SRC" "$STAGE/$APP_NAME"

FW_ROOT="$(find "$STAGE/$APP_NAME/Contents/Frameworks" -maxdepth 1 -name '*.framework' -type d | head -n 1)"
if [ -n "$FW_ROOT" ] && [ -d "$FW_ROOT/Versions/$VERSION" ]; then
  FW="$FW_ROOT/Versions/$VERSION"
else
  FW="$FW_ROOT/Versions/Current"
fi

if [ -d "$FW/Libraries" ]; then
  find "$FW/Libraries" -maxdepth 2 -type f \( -name "*.dylib" -o -perm +111 \) | while read -r f; do
    codesign --force --sign - "$f"
  done
fi
if [ -d "$FW/Helpers" ]; then
  find "$FW/Helpers" -maxdepth 1 -name "*.app" -type d | while read -r h; do
    codesign --force --sign - "$h"
  done
  find "$FW/Helpers" -maxdepth 1 -type f -perm +111 | while read -r h; do
    codesign --force --sign - "$h"
  done
fi
if [ -d "$FW/XPCServices" ]; then
  find "$FW/XPCServices" -maxdepth 1 -name "*.xpc" -type d | while read -r x; do
    codesign --force --sign - "$x"
  done
fi
codesign --force --sign - "$FW"
codesign --force --sign - "$STAGE/$APP_NAME"
codesign --verify --deep --strict "$STAGE/$APP_NAME"

mkdir -p "$OUT_DIR"
TARBALL="$OUT_DIR/zan-host-${VERSION}-darwin-arm64.tar.gz"
COPYFILE_DISABLE=1 tar -C "$STAGE" -czf "$TARBALL" "$APP_NAME"
shasum -a 256 "$TARBALL" | awk '{print $1}' > "${TARBALL}.sha256"

echo "Packaged: $TARBALL"
echo "SHA256:   $(cat "${TARBALL}.sha256")"
