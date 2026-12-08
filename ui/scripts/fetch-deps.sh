#!/usr/bin/env bash
# Fetches the pinned public infrastructure dependency (`AFK-surf/invar`) into
# `ui/deps/` using a zero-symlink layout that works identically on macOS,
# Linux, and Windows (Git Bash).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=../deps.env
source "$ROOT/ui/deps.env"

checkout_pinned() {
  local repo="$1"
  local rev="$2"
  local dest="$3"
  if [ -d "$dest/.git" ]; then
    local cur
    cur="$(git -C "$dest" rev-parse HEAD 2>/dev/null || true)"
    if [ "$cur" = "$rev" ]; then
      return 0
    fi
    git -C "$dest" fetch --depth=1 origin "$rev"
    git -C "$dest" checkout --force "$rev"
  else
    rm -rf "$dest"
    mkdir -p "$(dirname "$dest")"
    git clone --filter=blob:none --no-checkout "$repo" "$dest"
    git -C "$dest" fetch --depth=1 origin "$rev"
    git -C "$dest" checkout --force "$rev"
  fi
}

checkout_pinned "https://github.com/AFK-surf/invar.git" "$INVAR_REV" "$ROOT/ui/deps/invar"
