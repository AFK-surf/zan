#!/usr/bin/env bash
# Fetches the pinned public infrastructure dependencies into `ui/deps/` using a
# zero-symlink layout that works identically on macOS, Linux, and Windows (Git Bash):
# `AFK-surf/invar` in full, and only the `std/` of `AFK-surf/pion` (the standard
# library `{ std = true }` dependencies resolve in through `PION_SRC=ui/deps/pion`),
# both at the revisions `ui/deps.env` pins, and the icon pack `ui/scripts/deps-icons.sh` writes.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=../deps.env
source "$ROOT/ui/deps.env"

atomic_publish_dir() {
  local src="$1"
  local dst="$2"
  # Use direct rename(2) semantics (never POSIX mv's move-into-existing-dir behavior).
  if command -v python3 >/dev/null 2>&1; then
    python3 -c 'import os, sys; os.rename(sys.argv[1], sys.argv[2])' "$src" "$dst" 2>/dev/null
  elif command -v node >/dev/null 2>&1; then
    node -e 'require("fs").renameSync(process.argv[1], process.argv[2])' "$src" "$dst" 2>/dev/null
  else
    mv -T "$src" "$dst" 2>/dev/null
  fi
}

checkout_pinned() {
  local repo="$1"
  local rev="$2"
  local dest="$3"
  local sparse="${4:-}"
  if [ -e "$dest/.git" ]; then
    local cur
    cur="$(git -C "$dest" rev-parse HEAD 2>/dev/null || true)"
    if [ "$cur" = "$rev" ]; then
      return 0
    fi
    if [ -n "$(git -C "$dest" status --porcelain 2>/dev/null || true)" ]; then
      echo "ERROR: $dest has uncommitted changes; refusing to overwrite or delete local work. Commit/stash first." >&2
      return 1
    fi
    git -C "$dest" fetch --depth=1 origin "$rev"
    git -C "$dest" checkout --detach --no-overwrite-ignore "$rev"
  elif [ -e "$dest" ]; then
    echo "ERROR: $dest exists without git metadata (.git missing); refusing to delete automatically. Remove or back it up manually first." >&2
    return 1
  else
    local parent
    parent="$(dirname "$dest")"
    mkdir -p "$parent"
    TMP_STAGE="$(mktemp -d "${parent}/.fetch-$(basename "$dest").XXXXXX")"
    trap 'rm -rf "${TMP_STAGE:-}"' EXIT INT TERM
    # Fetch just the pin, without first cloning branch histories. Invar needs all
    # blobs at this revision, whereas Pion only materializes std/ and root files.
    git init -q "$TMP_STAGE/repo"
    git -C "$TMP_STAGE/repo" remote add origin "$repo"
    if [ -n "$sparse" ]; then
      git -C "$TMP_STAGE/repo" sparse-checkout set "$sparse"
      git -C "$TMP_STAGE/repo" fetch --depth=1 --no-tags --filter=blob:none origin "$rev"
    else
      git -C "$TMP_STAGE/repo" fetch --depth=1 --no-tags origin "$rev"
    fi
    git -C "$TMP_STAGE/repo" checkout --detach --no-overwrite-ignore "$rev"
    if atomic_publish_dir "$TMP_STAGE/repo" "$dest"; then
      rmdir "$TMP_STAGE"
      TMP_STAGE=""
      trap - EXIT INT TERM
      return 0
    fi
    # Lost a concurrent fresh-clone race: discard our staging copy and verify the winner.
    rm -rf "$TMP_STAGE"
    TMP_STAGE=""
    trap - EXIT INT TERM
    local cur
    cur="$(git -C "$dest" rev-parse HEAD 2>/dev/null || true)"
    if [ "$cur" = "$rev" ] && [ -z "$(git -C "$dest" status --porcelain 2>/dev/null || true)" ]; then
      return 0
    fi
    echo "ERROR: concurrent fetch left $dest at unexpected state (HEAD=${cur:-missing}, expected $rev)." >&2
    return 1
  fi
}

checkout_pinned "${INVAR_REPO_URL:-https://github.com/AFK-surf/invar.git}" "$INVAR_REV" "$ROOT/ui/deps/invar"
checkout_pinned "${PION_REPO_URL:-https://github.com/AFK-surf/pion.git}" "$PION_REV" "$ROOT/ui/deps/pion" std
# The icon pack shell_ui and installer/ui draw (Central Icons; ZAN_ICONS=invar for invar's own): see deps-icons.sh.
bash "$ROOT/ui/scripts/deps-icons.sh"
