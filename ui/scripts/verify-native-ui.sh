#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PIONC="${PIONC:-pionc}"

# 1. Verify zero Glass::liquid anywhere in Zan native UI packages (macOS/Windows Apple Two-Layer rule).
if grep -rn "Glass::liquid" "$ROOT/ui/packages"; then
  echo "ERROR: Glass::liquid found in ui/packages (forbidden on sidebar/content surfaces)" >&2
  exit 1
fi

# 1b. Run pure C++20 offline state machine unit tests (-Wall -Wextra -Werror).
# Fail loudly if no C++20 compiler is available (never silently skip a gate).
CXX_BIN="${CXX:-clang++}"
if ! command -v "$CXX_BIN" >/dev/null 2>&1; then
  echo "ERROR: C++20 compiler '$CXX_BIN' not found (required for offline C++ unit tests)" >&2
  exit 1
fi
SANITIZE_FLAGS=()
if [ "$(uname -s)" = "Darwin" ] || [ "$(uname -s)" = "Linux" ]; then
  SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
GATE_BIN="$(mktemp -t zan_profile_gate_test)"
DELETE_BIN="$(mktemp -t zan_profile_delete_test)"
trap 'rm -f "$GATE_BIN" "$DELETE_BIN"' EXIT
"$CXX_BIN" -std=c++20 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}" \
  -I"$ROOT/engine/overlay" \
  "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc" \
  "$ROOT/ui/scripts/profile_gate_test.cc" -o "$GATE_BIN"
"$GATE_BIN"
"$CXX_BIN" -std=c++20 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}" \
  -I"$ROOT/engine/overlay" \
  "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_profile_delete.cc" \
  "$ROOT/ui/scripts/profile_delete_test.cc" -o "$DELETE_BIN"
"$DELETE_BIN"
CXX="$CXX_BIN" python3 "$ROOT/ui/scripts/store_sidebar_regression_test.py"
CXX="$CXX_BIN" python3 "$ROOT/ui/scripts/store_io_test.py"
CXX="$CXX_BIN" python3 "$ROOT/ui/scripts/delete_lifecycle_test.py"

# 2. Run Pion + Invar headless ui::Tester & lg::assert_apple_ui unit tests.
(cd "$ROOT" && "$PIONC" test ui/packages/zan_shell)

# 3. Build macOS cdylib and run the real AppKit ABI/IME/Return/Draft/DragRect/AX smoke test.
if [ "$(uname -s)" = "Darwin" ]; then
  mkdir -p "$ROOT/ui/out"
  DYLIB="$ROOT/ui/out/libzan_invar_shell.dylib"
  (cd "$ROOT" && "$PIONC" build --no-main --emit-cdylib "$DYLIB" ui/packages/zan_shell)
  TMP_BIN="$(mktemp -t zan_appkit_smoke)"
  trap 'rm -f "$GATE_BIN" "$DELETE_BIN" "$TMP_BIN"' EXIT
  clang -fobjc-arc -O2 -framework Cocoa \
    -I"$ROOT/engine/overlay/chrome/browser/ui/zan" \
    "$ROOT/ui/scripts/appkit_smoke.m" -o "$TMP_BIN"
  "$TMP_BIN" "$DYLIB"
fi
