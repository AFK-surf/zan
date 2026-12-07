#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PIONC="${PIONC:-pionc}"

# 1. Verify zero Glass::liquid anywhere in Zan native UI packages (macOS/Windows Apple Two-Layer rule).
if grep -rn "Glass::liquid" "$ROOT/ui/packages"; then
  echo "ERROR: Glass::liquid found in ui/packages (forbidden on sidebar/content surfaces)" >&2
  exit 1
fi

# 1b. Run pure C++20 per-window TabSlotHydrator unit tests (-Wall -Wextra -Werror).
CXX_BIN="${CXX:-clang++}"
if command -v "$CXX_BIN" >/dev/null 2>&1; then
  SLOTS_BIN="$(mktemp -t zan_tab_slots_test)"
  "$CXX_BIN" -std=c++20 -Wall -Wextra -Werror \
    -I"$ROOT/engine/overlay" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_tab_slots.cc" \
    "$ROOT/ui/scripts/tab_slots_test.cc" -o "$SLOTS_BIN"
  "$SLOTS_BIN"
  rm -f "$SLOTS_BIN"
fi

# 2. Run Pion + Invar headless ui::Tester & lg::assert_apple_ui unit tests.
(cd "$ROOT" && "$PIONC" test ui/packages/zan_shell)

# 3. Build macOS cdylib and run the real AppKit ABI/IME/Return/Draft/DragRect/AX smoke test.
if [ "$(uname -s)" = "Darwin" ]; then
  mkdir -p "$ROOT/ui/out"
  DYLIB="$ROOT/ui/out/libzan_invar_shell.dylib"
  (cd "$ROOT" && "$PIONC" build --no-main --emit-cdylib "$DYLIB" ui/packages/zan_shell)
  TMP_BIN="$(mktemp -t zan_appkit_smoke)"
  trap 'rm -f "$TMP_BIN"' EXIT
  clang -fobjc-arc -O2 -framework Cocoa \
    -I"$ROOT/engine/overlay/chrome/browser/ui/zan" \
    "$ROOT/ui/scripts/appkit_smoke.m" -o "$TMP_BIN"
  "$TMP_BIN" "$DYLIB"
fi
