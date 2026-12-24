#!/usr/bin/env bash
# Writes the icon pack ui/packages/shell_ui and installer/ui draw their icons from: ui/deps/icon_pack and
# installer/deps/icon_pack (both gitignored; fetch-deps.sh runs this).
#
#   bash ui/scripts/deps-icons.sh                  # default: invar-icons from AFK-surf/invar-component (MIT)
#   ZAN_ICONS=central bash ui/scripts/deps-icons.sh # Central Icons by Iconists (opt-in)
#   ZAN_ICONS=invar bash ui/scripts/deps-icons.sh   # the empty pack: invar's own MIT icons by the same names, no network
#
# Central Icons are licensed to AFK for its products (https://iconists.co/license): they may be drawn in Zan's own
# builds, but the icons themselves must not be handed on. So they are never committed here: this script fetches the
# pinned npm packages (checked against their SHA-256 below; archives or legacy full trees in ui/deps/icon_pack_src are reused,
# offline) and generates only the names in ui/scripts/icon_map.txt (at most 300 per style, as the license says).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VER=1.2.31
OUTLINED_SHA256=689659109abf03f0de5fd9dbc4bf8ad20403780229737a02f9305455e8257618
FILLED_SHA256=e3f4b3ea0abb099b86474af691f6f0ba242d461b1c3c7303bcfc106407b0b84d
# (the set of 2026-12-23 with the later `face` and `paintbrush-round` added: icons/2026-12-23-face-paintbrush there)
INVAR_ICONS_REV=6430a9ca7c8d34e1d285982718300a0c4eb325d9
INVAR_ICONS_REPO_URL="${INVAR_ICONS_REPO_URL:-https://github.com/AFK-surf/invar-component.git}"
MODE="${ZAN_ICONS:-invar-icons}"

PY=""
for c in python3 python; do
  if "$c" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
    PY="$c"
    break
  fi
done

# rename(2) a directory onto a path that must not exist (never POSIX mv's move-into-existing-dir).
rename_dir() {
  if [ -n "$PY" ]; then
    "$PY" -c 'import os, sys; os.rename(sys.argv[1], sys.argv[2])' "$1" "$2" 2>/dev/null
  else
    node -e 'require("fs").renameSync(process.argv[1], process.argv[2])' "$1" "$2" 2>/dev/null
  fi
}

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

mkdir -p "$ROOT/ui/deps"
STAGE="$(mktemp -d "$ROOT/ui/deps/.icon_pack.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT INT TERM

case "$MODE" in
  invar-icons)
    CACHE="$ROOT/ui/deps/icon_pack_src/invar-icons-$INVAR_ICONS_REV"
    if [ ! -f "$CACHE/data.pion" ] || [ ! -f "$CACHE/draw.pion" ] || [ ! -f "$CACHE/list.pion" ]; then
      git init -q "$STAGE/invar-component"
      git -C "$STAGE/invar-component" remote add origin "$INVAR_ICONS_REPO_URL"
      git -C "$STAGE/invar-component" sparse-checkout set packages/invar_icons/src
      git -C "$STAGE/invar-component" fetch --depth=1 --no-tags --filter=blob:none origin "$INVAR_ICONS_REV"
      git -C "$STAGE/invar-component" checkout --detach --no-overwrite-ignore "$INVAR_ICONS_REV"
      SRC_DIR="$STAGE/invar-component/packages/invar_icons/src"
      for f in data.pion draw.pion list.pion; do
        [ -f "$SRC_DIR/$f" ] || { echo "deps-icons: missing packages/invar_icons/src/$f at $INVAR_ICONS_REV" >&2; exit 1; }
      done
      mkdir -p "$ROOT/ui/deps/icon_pack_src"
      TMP_CACHE="$(mktemp -d "$ROOT/ui/deps/icon_pack_src/.invar-icons.XXXXXX")"
      cp "$SRC_DIR/data.pion" "$SRC_DIR/draw.pion" "$SRC_DIR/list.pion" "$TMP_CACHE/"
      if ! rename_dir "$TMP_CACHE" "$CACHE"; then
        rm -rf "$TMP_CACHE"
        for f in data.pion draw.pion list.pion; do
          [ -f "$CACHE/$f" ] || { echo "deps-icons: failed to cache invar-icons at $CACHE" >&2; exit 1; }
        done
      fi
    fi
    mkdir -p "$STAGE/pack/src"
    cp "$ROOT/ui/scripts/icon_pack_invar_icons/pion.toml.in" "$STAGE/pack/pion.toml"
    cp "$ROOT/ui/scripts/icon_pack_invar_icons/pack.pion.in" "$STAGE/pack/src/pack.pion"
    cp "$CACHE/data.pion" "$CACHE/draw.pion" "$CACHE/list.pion" "$STAGE/pack/src/"
    ;;
  invar)
    mkdir -p "$STAGE/pack/src"
    cp "$ROOT/ui/scripts/icon_pack_empty/pion.toml.in" "$STAGE/pack/pion.toml"
    cp "$ROOT/ui/scripts/icon_pack_empty/pack.pion.in" "$STAGE/pack/src/pack.pion"
    ;;
  central)
    [ -n "$PY" ] || { echo "deps-icons: ZAN_ICONS=central needs Python 3.8+ (ZAN_ICONS=invar needs none)" >&2; exit 1; }
    CACHE="$ROOT/ui/deps/icon_pack_src/$VER"
    # Keep old full checkouts usable offline. A map-specific subset lives only in STAGE:
    # the next checkout may select different modules from the same two archives.
    if [ ! -f "$CACHE/outlined/package/package.json" ] || [ ! -f "$CACHE/filled/package/package.json" ]; then
      ARCHIVES="$CACHE-tgz"
      mkdir -p "$ARCHIVES"
      packages=()
      for style in outlined filled; do
        if [ ! -f "$ARCHIVES/$style.tgz" ]; then
          packages+=("@central-icons-react/round-$style-radius-2-stroke-2@$VER")
        fi
      done
      if [ "${#packages[@]}" -gt 0 ]; then
        (cd "$STAGE" && npm pack --silent --prefer-offline "${packages[@]}" >/dev/null)
        for style in outlined filled; do
          tgz="$STAGE/central-icons-react-round-$style-radius-2-stroke-2-$VER.tgz"
          if [ -f "$tgz" ]; then
            want="$OUTLINED_SHA256"
            [ "$style" = filled ] && want="$FILLED_SHA256"
            got="$(sha256_of "$tgz")"
            if [ "$got" != "$want" ]; then
              echo "deps-icons: $tgz has SHA-256 $got, expected $want" >&2
              exit 1
            fi
            # Only publish a verified, complete archive. Concurrent writers have identical bytes.
            mv -f "$tgz" "$ARCHIVES/$style.tgz"
          fi
        done
      fi
      "$PY" -I "$ROOT/ui/scripts/gen_icon_pack.py" --from-tgz \
        "$ARCHIVES/outlined.tgz" "$OUTLINED_SHA256" \
        "$ARCHIVES/filled.tgz" "$FILLED_SHA256" \
        "$ROOT/ui/deps/icon_pack" "$ROOT/installer/deps/icon_pack"
      echo "deps-icons: ui/deps/icon_pack, installer/deps/icon_pack ($MODE)"
      exit 0
    fi
    "$PY" -I "$ROOT/ui/scripts/gen_icon_pack.py" "$STAGE/pack" "$CACHE/outlined/package" "$CACHE/filled/package"
    ;;
  *)
    echo "deps-icons: ZAN_ICONS must be invar-icons, central, or invar, got $MODE" >&2
    exit 1
    ;;
esac

# Publish to each package's deps/ (its paint resolves to the sibling deps/invar): swapped in whole, left alone when
# already the same, and a concurrent run that publishes the same pack first wins.
publish() {
  local dst="$1"
  if [ -d "$dst" ] && diff -rq "$STAGE/pack" "$dst" >/dev/null 2>&1; then
    return 0
  fi
  mkdir -p "$(dirname "$dst")"
  local new old
  new="$(mktemp -d "$dst.new.XXXXXX")"
  cp -R "$STAGE/pack/." "$new/"
  old="$dst.old.$$"
  if [ -e "$dst" ]; then
    rename_dir "$dst" "$old" || true
  fi
  if ! rename_dir "$new" "$dst"; then
    rm -rf "$new"
    if ! diff -rq "$STAGE/pack" "$dst" >/dev/null 2>&1; then
      echo "deps-icons: $dst changed under a concurrent run" >&2
      return 1
    fi
  fi
  rm -rf "$old"
}
publish "$ROOT/ui/deps/icon_pack"
publish "$ROOT/installer/deps/icon_pack"
echo "deps-icons: ui/deps/icon_pack, installer/deps/icon_pack ($MODE)"
