#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PIONC="${PIONC:-pionc}"

# 1. Verify zero Glass::liquid, zero liquid_toggle_node, and zero unauthorized `<lg::TextField>`/`<lg::Button>`
#    across BOTH `ui/packages/zan_shell` and vendored `ui/packages/shell_ui`
#    (material rule: sidebar has 0 glass; floating overlays use single-layer outer glass shells with flat interior controls).
if grep -rn --include='*.pion' "Glass::liquid\|liquid_toggle_node" "$ROOT/ui/packages/zan_shell" "$ROOT/ui/packages/shell_ui"; then
  echo "ERROR: Glass::liquid or liquid_toggle_node found in ui/packages/{zan_shell,shell_ui} (forbidden nested/sidebar glass)" >&2
  exit 1
fi
if grep -rn --include='*.pion' "<lg::TextField\|<lg::Button" "$ROOT/ui/packages/zan_shell" "$ROOT/ui/packages/shell_ui"; then
  echo "ERROR: unauthorized <lg::TextField>/<lg::Button> found in ui/packages/{zan_shell,shell_ui} (use flat controls)" >&2
  exit 1
fi
bash "$ROOT/ui/scripts/check-pr-budget.sh"

# 1a. Verify installer/deps.env stays in strict lockstep with ui/deps.env (R01 SSOT).
UI_PINS="$(grep -E '^(PION_REV|INVAR_REV)=' "$ROOT/ui/deps.env" | sort)"
INST_PINS="$(grep -E '^(PION_REV|INVAR_REV)=' "$ROOT/installer/deps.env" | sort)"
if [ "$UI_PINS" != "$INST_PINS" ]; then
  echo "ERROR: installer/deps.env drifted from ui/deps.env (R01 SSOT violation):" >&2
  diff -u <(printf '%s\n' "$UI_PINS") <(printf '%s\n' "$INST_PINS") >&2 || true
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
WIN_LAYOUT_BIN="$(mktemp -t zan_win_layout_policy_test)"
trap 'rm -f "$GATE_BIN" "$WIN_LAYOUT_BIN"' EXIT
# Run the 11 independent C++20 offline unit tests in parallel (bounded by CPU count),
# preserving deterministic output ordering and propagating any failure.
ROOT="$ROOT" CXX="$CXX_BIN" GATE_BIN="$GATE_BIN" WIN_LAYOUT_BIN="$WIN_LAYOUT_BIN" \
SANITIZE_FLAGS_STR="${SANITIZE_FLAGS[*]:-}" python3 - <<'PY'
import os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root = os.environ["ROOT"]
cxx = os.environ["CXX"]
san = os.environ.get("SANITIZE_FLAGS_STR", "").split()
gate_bin = os.environ["GATE_BIN"]
win_layout_bin = os.environ["WIN_LAYOUT_BIN"]

base_cxx = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", *san, f"-I{root}/engine/overlay"]
tasks = [
    ("profile_gate_test", [
        [*base_cxx, f"{root}/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc", f"{root}/ui/scripts/profile_gate_test.cc", "-o", gate_bin],
        [gate_bin],
    ]),
    ("win_layout_policy_test", [
        [*base_cxx, f"{root}/ui/scripts/win_layout_policy_test.cc", "-o", win_layout_bin],
        [win_layout_bin],
    ]),
    ("store_sidebar_regression_test", [["python3", f"{root}/ui/scripts/store_sidebar_regression_test.py"]]),
    ("store_io_test", [["python3", f"{root}/ui/scripts/store_io_test.py"]]),
    ("member_rescue_test", [["python3", f"{root}/ui/scripts/member_rescue_test.py"]]),
    ("delete_lifecycle_test", [["python3", f"{root}/ui/scripts/delete_lifecycle_test.py"]]),
    ("multiprofile_ux_test", [["python3", f"{root}/ui/scripts/multiprofile_ux_test.py"]]),
    ("vts_hover_probe_test", [["python3", f"{root}/ui/scripts/vts_hover_probe_test.py"]]),
    ("compact_header_policy_test", [["python3", f"{root}/ui/scripts/compact_header_policy_test.py"]]),
    ("vsync_pump_test", [["python3", f"{root}/ui/scripts/vsync_pump_test.py"]]),
    ("updater_wire_parity_test", [["python3", f"{root}/ui/scripts/updater_wire_parity_test.py"]]),
]

def run_task(item):
    name, cmds = item
    out_chunks = []
    for cmd in cmds:
        try:
            proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=180)
        except subprocess.TimeoutExpired as exc:
            if exc.stdout:
                out_chunks.append(exc.stdout if isinstance(exc.stdout, str) else exc.stdout.decode("utf-8", "replace"))
            out_chunks.append(f"ERROR: C++20 unit test '{name}' timed out after 180s\n")
            return (name, 124, "".join(out_chunks))
        if proc.stdout:
            out_chunks.append(proc.stdout)
        if proc.returncode != 0:
            return (name, proc.returncode, "".join(out_chunks))
    return (name, 0, "".join(out_chunks))

workers = max(1, min(os.cpu_count() or 2, 4))
with ThreadPoolExecutor(max_workers=workers) as pool:
    results = list(pool.map(run_task, tasks))

failed = False
for name, rc, output in results:
    if output:
        sys.stdout.write(output)
        sys.stdout.flush()
    if rc != 0:
        sys.stderr.write(f"ERROR: C++20 unit test '{name}' failed with exit code {rc}\n")
        failed = True
if failed:
    sys.exit(1)
PY

# 2. Run Pion + Invar headless ui::Tester & lg::assert_apple_ui unit tests.
(cd "$ROOT" && "$PIONC" test ui/packages/zan_shell)

# 3. Build macOS cdylib and run the real AppKit ABI/IME/Return/Draft/DragRect/AX smoke test.
if [ "$(uname -s)" = "Darwin" ]; then
  mkdir -p "$ROOT/ui/out"
  DYLIB="$ROOT/ui/out/libzan_invar_shell.dylib"
  (cd "$ROOT" && "$PIONC" build --no-main --emit-cdylib "$DYLIB" ui/packages/zan_shell)
  TMP_BIN="$(mktemp -t zan_appkit_smoke)"
  trap 'rm -f "$GATE_BIN" "$WIN_LAYOUT_BIN" "$TMP_BIN"' EXIT
  clang -fobjc-arc -O2 -framework Cocoa \
    -I"$ROOT/engine/overlay/chrome/browser/ui/zan" \
    "$ROOT/ui/scripts/appkit_smoke.m" -o "$TMP_BIN"
  "$TMP_BIN" "$DYLIB"
fi
