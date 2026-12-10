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
GATE_DIR="$(mktemp -d -t zan_cpp20_tests)"
trap 'rm -rf "$GATE_DIR"' EXIT
# Auto-discover and run all independent C++20 (*.cc) and Python (*_test.py) offline unit
# tests in parallel (bounded by CPU count), preserving deterministic output ordering.
ROOT="$ROOT" CXX="$CXX_BIN" GATE_DIR="$GATE_DIR" \
SANITIZE_FLAGS_STR="${SANITIZE_FLAGS[*]:-}" python3 - <<'PY'
import glob, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root = os.environ["ROOT"]
cxx = os.environ["CXX"]
san = os.environ.get("SANITIZE_FLAGS_STR", "").split()
gate_dir = os.environ["GATE_DIR"]

base_cxx = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", *san, f"-I{root}/engine/overlay"]
extra_cc_srcs = {
    "profile_gate_test.cc": [f"{root}/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc"],
}
cc_tests = sorted(glob.glob(f"{root}/ui/scripts/*_test.cc"))
py_tests = sorted(glob.glob(f"{root}/ui/scripts/*_test.py"))

tasks = []
for src in cc_tests:
    base = os.path.basename(src)
    name = base[:-3]
    out_bin = os.path.join(gate_dir, name)
    srcs = [*extra_cc_srcs.get(base, []), src]
    tasks.append((name, [[*base_cxx, *srcs, "-o", out_bin], [out_bin]]))
for script in py_tests:
    tasks.append((os.path.basename(script)[:-3], [[sys.executable, script]]))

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
print(f"CPP20_OFFLINE_TESTS_OK: {len(results)}/{len(results)} passed (auto-discovered, {workers}-way parallel)")
PY

# 2. Run Pion + Invar headless ui::Tester & lg::assert_apple_ui unit tests.
(cd "$ROOT" && "$PIONC" test ui/packages/shell_ui)
(cd "$ROOT" && "$PIONC" test ui/packages/zan_shell)

# 3. Build macOS cdylib and run the real AppKit ABI/IME/Return/Draft/DragRect/AX smoke test.
if [ "$(uname -s)" = "Darwin" ]; then
  mkdir -p "$ROOT/ui/out"
  DYLIB="$ROOT/ui/out/libzan_invar_shell.dylib"
  (cd "$ROOT" && "$PIONC" build --no-main --emit-cdylib "$DYLIB" ui/packages/zan_shell)
  TMP_BIN="$(mktemp -t zan_appkit_smoke)"
  trap 'rm -rf "$GATE_DIR"; rm -f "$TMP_BIN"' EXIT
  clang -fobjc-arc -O2 -framework Cocoa \
    -I"$ROOT/engine/overlay/chrome/browser/ui/zan" \
    "$ROOT/ui/scripts/appkit_smoke.m" -o "$TMP_BIN"
  "$TMP_BIN" "$DYLIB"
fi
