#!/usr/bin/env bash
set -euo pipefail

# What the long leak gate (step 4) is for: the pins and what the packages are built from, the embed layer and what
# it keeps for a surface and lets go at its detach (entry.pion's two maps, diagnostics.pion's, frame_log's records),
# the gate, and what runs it (this script, the CI workflow). The one list, and the one place that says what changed:
# `--leak-long-not-due <base> [<head>]` exits 0 only when it can tell that the long form is not due (so this script
# failing in any way never says so), and CI's .github/scripts/classify-ci-changes.sh asks it. A file renamed counts
# under both its names (--no-renames), so one of these moved elsewhere and changed is still one of these; and where
# what changed cannot be told, the long form is due. (Before anything below that needs the toolchain or the pins:
# the classifier runs this on Linux.)
LEAK_LONG_PATHS='^(ui/deps\.env|ui/packages/(zan_shell|shell_ui)/pion\.(toml|lock)|ui/packages/zan_shell/src/(entry\.pion|diagnostics\.pion|zan_invar_bridge\.c)|ui/packages/frame_log/.*|engine/overlay/chrome/browser/ui/zan/zan_invar_abi\.h|ui/scripts/(appkit_leak_gate\.m|appkit_leak_judge\.h|verify-native-ui\.sh)|\.github/workflows/ci\.yml)$'
LEAK_SELF_CHECK_PATHS='^(ui/scripts/(appkit_leak_gate\.m|appkit_leak_judge\.h|verify-native-ui\.sh))$'
# Internal classifier input only. Require the whole producer stream, at least
# one path and a final empty record. A missing answer keeps the gate due.
if [[ "${1:-}" == --leak-long-from-diff ]]; then
  [[ $# == 3 && -f "$2" && -s "$2" && -n "$3" ]] || exit 1
  paths=()
  while IFS= read -r -d '' path; do
    if [[ -z "$path" ]]; then
      (( ${#paths[@]} )) || exit 1
      if IFS= read -r -d '' path || [[ -n "$path" ]]; then exit 1; fi
      # Check the exact bytes we consumed, without reopening a replaceable path.
      actual="$(printf '%s\0' "${paths[@]}" '' | cksum)"
      [[ "$actual" == "$3" ]] || exit 1
      echo not-due
      exit 0
    fi
    [[ "$path" =~ $LEAK_LONG_PATHS ]] && exit 1
    paths+=("$path")
  done < "$2"
  exit 1
fi

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
diff_matches_paths() { # <regex> <label> <base> [<head>]: whether changed paths match <regex>
  local regex="$1" label="$2" changed path due=1
  shift 2
  changed="$(mktemp)"
  # -z: the paths as they are, each ended by a NUL (without it git quotes one that is not plain ASCII, and no
  # quoted path is one of these).
  if ! git -C "$ROOT" diff -z --name-only --no-renames "$@" >"$changed"; then
    rm -f "$changed"
    echo "$label: what changed cannot be told (git diff $* failed), so it is due" >&2
    return 0
  fi
  while IFS= read -r -d '' path; do
    if [[ "$path" =~ $regex ]]; then due=0; break; fi
  done <"$changed"
  rm -f "$changed"
  return "$due"
}
leak_long_due() { # <base> [<head>]: what changed since <base>, to <head> or else in the tree as it stands
  diff_matches_paths "$LEAK_LONG_PATHS" "leak gate" "$@"
}
leak_self_check_due() { # <base> [<head>]: what changed since <base>, to <head> or else in the tree as it stands
  diff_matches_paths "$LEAK_SELF_CHECK_PATHS" "leak gate self-check" "$@"
}
if [ "${1:-}" = "--leak-long-not-due" ]; then
  if [ -z "${2:-}" ]; then echo "usage: verify-native-ui.sh --leak-long-not-due <base> [<head>]" >&2; exit 2; fi
  if leak_long_due "${@:2}"; then exit 1; fi
  exit 0
fi

# Resolve leak-gate tiering and self-check policy from env overrides, GitHub event, and git diff against origin/main.
# Kept above toolchain/Darwin setup so `--print-leak-policy` can query the single source of truth without building.
resolve_leak_gate_policy() {
  LEAK_LONG="${ZAN_LEAK_LONG:-}"
  local base="" has_base=""
  if [ -z "$LEAK_LONG" ] || { [ -z "${ZAN_LEAK_SELF_CHECK:-}" ] && [ "${GITHUB_EVENT_NAME:-}" != "workflow_dispatch" ]; }; then
    if base="$(git -C "$ROOT" merge-base origin/main HEAD 2>/dev/null)"; then
      has_base=1
    else
      has_base=0
    fi
  fi
  if [ -z "$LEAK_LONG" ]; then
    if [ "$has_base" = "1" ]; then
      if leak_long_due "$base"; then LEAK_LONG=1; else LEAK_LONG=0; fi
    else
      echo "leak gate: what this branch changes cannot be told (no merge base with origin/main), so the long form runs" >&2
      LEAK_LONG=1
    fi
  fi
  if [ "$LEAK_LONG" != "0" ] && [ "$LEAK_LONG" != "1" ]; then
    echo "ERROR: ZAN_LEAK_LONG=$LEAK_LONG is not 0 or 1" >&2
    exit 1
  fi

  LEAK_SELF_CHECK="${ZAN_LEAK_SELF_CHECK:-}"
  LEAK_SELF_CHECK_REASON=""
  if [ -z "$LEAK_SELF_CHECK" ]; then
    if [ "${GITHUB_EVENT_NAME:-}" = "workflow_dispatch" ]; then
      LEAK_SELF_CHECK=1
    elif [ "$has_base" = "1" ]; then
      if leak_self_check_due "$base"; then
        LEAK_SELF_CHECK=1
      else
        LEAK_SELF_CHECK=0
        LEAK_SELF_CHECK_REASON="no leak-gate script changes since origin/main; set ZAN_LEAK_SELF_CHECK=1 to force"
      fi
    elif [ "$LEAK_LONG" = "1" ]; then
      LEAK_SELF_CHECK=1
    else
      LEAK_SELF_CHECK=0
      LEAK_SELF_CHECK_REASON="LEAK_LONG=0 and no origin/main merge-base; set ZAN_LEAK_SELF_CHECK=1 to force"
    fi
  elif [ "$LEAK_SELF_CHECK" = "0" ]; then
    LEAK_SELF_CHECK_REASON="ZAN_LEAK_SELF_CHECK=0"
  elif [ "$LEAK_SELF_CHECK" != "1" ]; then
    echo "ERROR: ZAN_LEAK_SELF_CHECK=$LEAK_SELF_CHECK is not 0 or 1" >&2
    exit 1
  fi

  LEAK_GATE="${ZAN_LEAK_GATE:-}"
  LEAK_GATE_SKIP_REASON=""
  if [ -z "$LEAK_GATE" ]; then
    case "${GITHUB_EVENT_NAME:-}" in
      pull_request|merge_group|push)
        LEAK_GATE="$LEAK_LONG"
        if [ "$LEAK_GATE" = "0" ]; then
          LEAK_GATE_SKIP_REASON="LEAK_LONG=0; set ZAN_LEAK_GATE=1 to force"
        fi
        ;;
      *)
        LEAK_GATE=1
        ;;
    esac
  elif [ "$LEAK_GATE" = "0" ]; then
    LEAK_GATE_SKIP_REASON="ZAN_LEAK_GATE=0"
  elif [ "$LEAK_GATE" != "1" ]; then
    echo "ERROR: ZAN_LEAK_GATE=$LEAK_GATE is not 0 or 1" >&2
    exit 1
  fi
}

if [ "${1:-}" = "--print-leak-policy" ]; then
  if [ -n "${2:-}" ]; then
    ROOT="$2"
  fi
  resolve_leak_gate_policy
  printf 'LEAK_SELF_CHECK=%s LEAK_GATE=%s LEAK_LONG=%s\n' "$LEAK_SELF_CHECK" "$LEAK_GATE" "$LEAK_LONG"
  exit 0
fi

# With PIONC unset, use the toolchain bootstrapped for the pinned PION_REV when it is on this
# machine (~/.cache/shelf/pion-<rev>/out), so a stale `pionc` on PATH is never picked up silently.
if [ -z "${PIONC:-}" ]; then
  PION_REV="$(sed -n 's/^PION_REV=//p' "$ROOT/ui/deps.env")"
  SHELF="$HOME/.cache/shelf/pion-${PION_REV:0:10}/out"
  if [ -x "$SHELF/pionc2" ]; then
    export PIONC="$SHELF/pionc2" PION_QBE="$SHELF/qbe" PION_RT_LIB="$SHELF/libpionrt.a"
  fi
fi
PIONC="${PIONC:-pionc}"
# `{ std = true }` dependencies (std/json, ...) resolve in `$PION_SRC/std`: default it to the std/ fetch-deps.sh pins
# to PION_REV in ui/deps/pion (a toolchain from ~/.cache/shelf or CI's toolchain cache has none beside it).
if [ -z "${PION_SRC:-}" ] && [ -f "$ROOT/ui/deps/pion/std/os/pion.toml" ]; then export PION_SRC="$ROOT/ui/deps/pion"; fi

# Which steps run: all of them by default (what to run before a push), or one of CI's two halves. `--offline-only`
# is steps 1-1b, which need no toolchain and no Mac (CI's Linux native-ui-offline job); `--macos-only` is steps 2-4,
# the Pion tests, the cdylib and the AppKit gates (CI's macos-15 native-ui job). Either is followed by the usual
# arguments (`--base <ref>` for step 1).
STEPS=all
case "${1:-}" in
  --offline-only) STEPS=offline; shift ;;
  --macos-only) STEPS=macos; shift ;;
esac

# Fast loop while iterating: `verify-native-ui.sh --fast <shell_ui|zan_shell> [test name filter]`
# runs that package's tests only (seconds). The full gate below still runs once before a push.
if [ "${1:-}" = "--fast" ]; then
  PKG="${2:?usage: verify-native-ui.sh --fast <shell_ui|zan_shell> [filter]}"
  if [ -n "${3:-}" ]; then
    (cd "$ROOT" && "$PIONC" test "ui/packages/$PKG" --filter "$3")
  else
    (cd "$ROOT" && "$PIONC" test "ui/packages/$PKG")
  fi
  exit 0
fi

GATE_DIR=""
LEAK_BIN=""
trap 'rm -rf "$GATE_DIR" "$LEAK_BIN"' EXIT

if [ "$STEPS" != macos ]; then
# 1. Verify zero Glass::liquid, `liquid_toggle_node` only in settings_kit's `sk_switch` (lens=false: no glass lens),
#    and zero unauthorized `<lg::TextField>`/`<lg::Button>` across BOTH `ui/packages/zan_shell` and vendored
#    `ui/packages/shell_ui` (material rule: sidebar has 0 glass but the footer's Update pill, one `lg::liquid_button_node`
#    tinted with the Space's color; floating overlays use single-layer outer glass shells with flat interior controls).
if grep -rn --include='*.pion' "Glass::liquid" "$ROOT/ui/packages/zan_shell" "$ROOT/ui/packages/shell_ui" ||
  grep -rn --include='*.pion' "liquid_toggle_node" "$ROOT/ui/packages/zan_shell" "$ROOT/ui/packages/shell_ui" | grep -v "/shell_ui/settings_kit.pion:"; then
  echo "ERROR: Glass::liquid, or liquid_toggle_node outside settings_kit's sk_switch, found in ui/packages/{zan_shell,shell_ui} (forbidden nested/sidebar glass)" >&2
  exit 1
fi
if ! awk '/liquid_toggle_node\(/{t=1} t&&/lens=false/{ok=1} t&&/^  \)/{exit} END{exit !ok}' "$ROOT/ui/packages/shell_ui/settings_kit.pion"; then
  echo "ERROR: settings_kit's liquid_toggle_node must pass lens=false (no glass lens in Settings)" >&2
  exit 1
fi
if grep -rn --include='*.pion' "<lg::TextField\|<lg::Button" "$ROOT/ui/packages/zan_shell" "$ROOT/ui/packages/shell_ui"; then
  echo "ERROR: unauthorized <lg::TextField>/<lg::Button> found in ui/packages/{zan_shell,shell_ui} (use flat controls)" >&2
  exit 1
fi
PR_BUDGET_BASE=""
if [ "${1:-}" = "--base" ]; then
  PR_BUDGET_BASE="${2:?expected PR base ref}"
fi

# 1b. Run pure C++20 offline state machine unit tests (-Wall -Wextra -Werror)
#     and pure C11 header syntax gate for C ABI boundary headers.
# Fail loudly if no C++20 compiler is available (never silently skip a gate).
CXX_BIN="${CXX:-clang++}"
if ! command -v "$CXX_BIN" >/dev/null 2>&1; then
  echo "ERROR: C++20 compiler '$CXX_BIN' not found (required for offline C++ unit tests)" >&2
  exit 1
fi
CC_BIN="${CC:-cc}"
if ! command -v "$CC_BIN" >/dev/null 2>&1; then
  echo "ERROR: C11 compiler '$CC_BIN' not found (required for C11 ABI header gate)" >&2
  exit 1
fi
printf '%s\n' \
  '#include "zan_drm_webview_api.h"' \
  '#include "zan_remote_api.h"' \
  'int zan_c11_abi_probe(void) { return (int)(sizeof(kZanRemoteKinds) + sizeof(ZanRemoteApi) + sizeof(ZanWebViewApi)); }' \
  | "$CC_BIN" -x c -std=c11 -Wall -Wextra -Werror -pedantic -fsyntax-only \
      -I"$ROOT/engine/overlay" -I"$ROOT/engine/overlay/chrome/browser/ui/zan" -
SANITIZE_FLAGS=()
if [ "$(uname -s)" = "Darwin" ] || [ "$(uname -s)" = "Linux" ]; then
  SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
GATE_DIR=""
if [ "$(uname -s)" = "Linux" ] && [ -d /dev/shm ] && [ -w /dev/shm ]; then
  SHM_AVAIL_KB="$(df -Pk /dev/shm 2>/dev/null | awk 'NR==2 { print $4 }')"
  if [ "${SHM_AVAIL_KB:-0}" -ge 524288 ] 2>/dev/null; then
    CANDIDATE_DIR="$(mktemp -d /dev/shm/zan_cpp20_tests.XXXXXX)"
    printf '#!/bin/sh\nexit 0\n' > "$CANDIDATE_DIR/.exec_probe"
    chmod +x "$CANDIDATE_DIR/.exec_probe"
    if "$CANDIDATE_DIR/.exec_probe" 2>/dev/null; then
      rm -f "$CANDIDATE_DIR/.exec_probe"
      GATE_DIR="$CANDIDATE_DIR"
    else
      rm -rf "$CANDIDATE_DIR"
    fi
  fi
fi
if [ -z "$GATE_DIR" ]; then
  GATE_DIR="$(mktemp -d -t zan_cpp20_tests.XXXXXX)"
fi
GATE_TMP="$GATE_DIR/tmp"
mkdir -p "$GATE_TMP"
# Auto-discover and run all independent static shell gates, C++20 (*.cc) and Python (*_test.py)
# offline unit tests in parallel (bounded by CPU count), scheduling longest harnesses first while
# preserving deterministic output order (shell gates first, then auto-discovered tests).
ROOT="$ROOT" CXX="$CXX_BIN" GATE_DIR="$GATE_DIR" TMPDIR="$GATE_TMP" \
PR_BUDGET_BASE="$PR_BUDGET_BASE" SANITIZE_FLAGS_STR="${SANITIZE_FLAGS[*]:-}" python3 - <<'PY'
import glob, json, math, os, re, signal, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor

root = os.environ["ROOT"]
cxx = os.environ["CXX"]
san = os.environ.get("SANITIZE_FLAGS_STR", "").split()
gate_dir = os.environ["GATE_DIR"]
pr_budget_base = os.environ.get("PR_BUDGET_BASE", "")

sys.path.insert(0, os.path.join(root, "ui", "scripts"))
from cpp_host_harness import CAS_DIR_ENV, CAS_PRUNE_ENV, CAS_STATS_ENV, PCH_DIR_ENV, cas_build, cas_miss_summary, cas_prune_unused, cas_stats, cas_summary, linker_flags

# Each compile here and in the *_test.py harnesses counts its outcome in ZAN_CPP_CAS_DIR's CAS (when set) here.
cas_stats_dir = os.path.join(gate_dir, "cas_stats")
os.environ[CAS_STATS_ENV] = cas_stats_dir
os.environ.setdefault(PCH_DIR_ENV, os.path.join(gate_dir, "pch"))

class CasBuild(list):
    def __init__(self, cmd, out):
        super().__init__(cmd)
        self.out = out

class CppTestRun(list):
    pass

_raw_slow_warn = os.environ.get("ZAN_CPP_TEST_SLOW_WARN_SECS", "").strip()
if _raw_slow_warn:
    try:
        cpp_test_slow_warn_secs = float(_raw_slow_warn)
    except ValueError:
        sys.exit(f"ERROR: invalid ZAN_CPP_TEST_SLOW_WARN_SECS={_raw_slow_warn!r} (expected a positive finite number)")
    if not math.isfinite(cpp_test_slow_warn_secs) or cpp_test_slow_warn_secs <= 0:
        sys.exit(f"ERROR: invalid ZAN_CPP_TEST_SLOW_WARN_SECS={_raw_slow_warn!r} (expected a positive finite number)")
else:
    cpp_test_slow_warn_secs = 30.0

def fmt_secs(seconds):
    if seconds < 0.1:
        return f"{seconds * 1000:.0f}ms"
    return f"{seconds:.2f}s" if seconds < 10.0 else f"{seconds:.1f}s"

base_cxx = [cxx, *linker_flags(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror", *san, f"-I{root}/engine/overlay"]
extra_cc_srcs = {
    "profile_gate_test.cc": [f"{root}/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc"],
    "peek_motion_policy_test.cc": [f"{root}/engine/overlay/chrome/browser/ui/zan/zan_peek_motion_policy.cc"],
}
extra_cc_flags = {
    # Heavy property fuzzer + exhaustive BFS model checker: -O1 cuts ASan/UBSan
    # runtime ~5-6x with only ~3s extra cold-compile time (net win on both cold
    # and warm CAS without slowing cold compiles of all other C++20 tests).
    "zan_sync_install_controller_prop_test.cc": ["-O1"],
}
def darwin_cc_libs(src_path):
    if sys.platform != "darwin":
        return []
    with open(src_path, encoding="utf-8", errors="replace") as fh:
        txt = fh.read()
    libs = []
    if re.search(r"^\s*#\s*include\s*<sqlite3\.h>", txt, re.M):
        libs.append("-lsqlite3")
    if re.search(r"^\s*#\s*include\s*<CoreFoundation/", txt, re.M):
        libs.extend(["-framework", "CoreFoundation"])
    return libs
# Start the static shell gates and slowest harnesses first (matching ui/scripts/run_win_tests.py)
# so they do not tail-run alone on one core after shorter tests finish.
RUN_FIRST = (
    "check-pr-budget.sh",
    "zan_sync_install_controller_prop_test.cc",
    "cpp_host_harness_test.py",
    "native_ci_test.py",
    "store_io_test.py",
    "inset_corner_masks_test.py",
    "webview_drag_host_test.py",
    "vts_hover_probe_test.py",
    "drag_card_widget_test.py",
    "toast_action_p2_test.py",
    "audit-surface-theme.sh",
    "updater_wire_parity_test.py",
)
cc_tests = sorted(glob.glob(f"{root}/ui/scripts/*_test.cc"))
py_tests = sorted(glob.glob(f"{root}/ui/scripts/*_test.py"))
for required in ("mac_remote_policy_test.cc", "win_remote_policy_test.cc", "remote_resize_test.py", "win_gpu_service_test.py", "win_remote_input_test.py", "win_remote_host_test.py", "win_remote_ax_test.py"):
    if f"{root}/ui/scripts/{required}" not in cc_tests + py_tests:
        sys.exit(f"Missing remote GPU gate: {required}")

budget_cmd = ["bash", f"{root}/ui/scripts/check-pr-budget.sh"]
if pr_budget_base:
    budget_cmd.extend(["--require-base", pr_budget_base])

skip_pr_budget = os.environ.get("ZAN_SKIP_PR_BUDGET") == "1" and not pr_budget_base
tasks = [
    ("audit-surface-theme", f"{root}/ui/scripts/audit-surface-theme.sh", [["bash", f"{root}/ui/scripts/audit-surface-theme.sh"]], False),
]
if skip_pr_budget:
    print("check-pr-budget: skipped (ZAN_SKIP_PR_BUDGET=1; covered by pr-redlines.yml)", flush=True)
else:
    tasks.append(("check-pr-budget", f"{root}/ui/scripts/check-pr-budget.sh", [budget_cmd], False))
for src in cc_tests:
    base = os.path.basename(src)
    name = base[:-3]
    out_bin = os.path.join(gate_dir, name)
    srcs = [*extra_cc_srcs.get(base, []), src]
    flags = extra_cc_flags.get(base, [])
    libs = darwin_cc_libs(src)
    tasks.append((name, src, [CasBuild([*base_cxx, *flags, *srcs, *libs, "-o", out_bin], out_bin), CppTestRun([out_bin])], True))
for script in py_tests:
    tasks.append((os.path.basename(script)[:-3], script, [[sys.executable, script]], True))
real_browser_py_tests = sorted(glob.glob(f"{root}/ui/scripts/real_browser/*_test.py"))
for script in real_browser_py_tests:
    tasks.append((f"real_browser_{os.path.basename(script)[:-3]}", script, [[sys.executable, script]], True))
crash_upload_script = f"{root}/ui/scripts/real_browser/test_crash_upload.py"
tasks.append((
    "test_crash_upload",
    crash_upload_script,
    [[sys.executable, crash_upload_script, "--self-test"]],
    True,
))
tasks.append((
    "real_browser_syntax_check",
    f"{root}/ui/scripts/real_browser/sync_five_scopes_e2e.py",
    [[
        sys.executable,
        "-c",
        (
            "import ast, glob, sys; "
            "paths = sorted(glob.glob(sys.argv[1])); "
            "assert paths, 'no real_browser/*.py found'; "
            "[ast.parse(open(p, encoding='utf-8').read(), filename=p) for p in paths]"
        ),
        f"{root}/ui/scripts/real_browser/*.py",
    ]],
    True,
))

def start_order(item):
    base = os.path.basename(item[1])
    return (RUN_FIRST.index(base) if base in RUN_FIRST else len(RUN_FIRST)), -os.path.getsize(item[1])

def run_task(item):
    name, cmds, is_unit_test = item
    started = time.monotonic()
    out_chunks = []
    cpp_run_secs = None
    def capture(cmd, timeout=180):
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=(os.name != "nt"))
        try:
            out, _ = proc.communicate(timeout=timeout)
            return proc.returncode, out or ""
        except subprocess.TimeoutExpired:
            pgid = proc.pid
            if os.name != "nt" and pgid > 0:
                for sig, wait_s in ((signal.SIGTERM, 0.5), (signal.SIGKILL, 0.0)):
                    try:
                        os.killpg(pgid, sig)
                    except ProcessLookupError:
                        pass
                    except PermissionError:
                        proc.terminate() if sig == signal.SIGTERM else proc.kill()
                    if wait_s:
                        try:
                            proc.wait(timeout=wait_s)
                        except subprocess.TimeoutExpired:
                            pass
            else:
                proc.kill()
            try:
                out, _ = proc.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                if proc.stdout:
                    proc.stdout.close()
                proc.wait()
                out = ""
            raise subprocess.TimeoutExpired(cmd, timeout, output=out)
    for cmd in cmds:
        is_cpp_run = isinstance(cmd, CppTestRun)
        cmd_started = time.monotonic()
        try:
            if isinstance(cmd, CasBuild):
                rc, out, _ = cas_build(list(cmd), cmd.out, run=capture)
            elif is_cpp_run:
                rc, out = capture(list(cmd))
            else:
                rc, out = capture(cmd)
        except subprocess.TimeoutExpired as exc:
            if exc.stdout:
                out_chunks.append(exc.stdout if isinstance(exc.stdout, str) else exc.stdout.decode("utf-8", "replace"))
            label = f"C++20 unit test '{name}'" if is_unit_test else f"offline gate '{name}'"
            out_chunks.append(f"ERROR: {label} timed out after 180s\n")
            return (name, 124, "".join(out_chunks), is_unit_test, time.monotonic() - started, cpp_run_secs)
        if out:
            out_chunks.append(out)
        if is_cpp_run:
            cpp_run_secs = time.monotonic() - cmd_started
        if rc != 0:
            return (name, rc, "".join(out_chunks), is_unit_test, time.monotonic() - started, cpp_run_secs)
    return (name, 0, "".join(out_chunks), is_unit_test, time.monotonic() - started, cpp_run_secs)

workers = max(1, min(os.cpu_count() or 2, 4))
indexed = list(enumerate(tasks))
with ThreadPoolExecutor(max_workers=workers) as pool:
    futures = {
        idx: pool.submit(run_task, (name, cmds, is_unit_test))
        for idx, (name, _, cmds, is_unit_test) in sorted(indexed, key=lambda pair: start_order(pair[1]))
    }
    results = [futures[idx].result() for idx in range(len(tasks))]

failed = False
unit_count = 0
for name, rc, output, is_unit_test, seconds, cpp_run_secs in results:
    if is_unit_test:
        unit_count += 1
    run_tag = f", run={fmt_secs(cpp_run_secs)}" if cpp_run_secs is not None else ""
    print(f"=== {name} (rc={rc}, {fmt_secs(seconds)}{run_tag}) ===", flush=True)
    if output:
        sys.stdout.write(output)
        sys.stdout.flush()
    if cpp_run_secs is not None and cpp_run_secs > cpp_test_slow_warn_secs:
        warn_msg = f"C++20 unit test '{name}' run phase took {fmt_secs(cpp_run_secs)} (> {fmt_secs(cpp_test_slow_warn_secs)} warn threshold; observational only)"
        prefix = "::warning title=Slow C++20 unit test::" if os.environ.get("GITHUB_ACTIONS") == "true" else "WARNING: "
        print(f"{prefix}{warn_msg}", flush=True)
    if rc != 0:
        label = f"C++20 unit test '{name}'" if is_unit_test else f"offline gate '{name}'"
        sys.stderr.write(f"ERROR: {label} failed with exit code {rc}\n")
        failed = True
slowest = ", ".join(
    f"{name} {fmt_secs(seconds)}"
    for name, _, _, _, seconds, _ in sorted(results, key=lambda r: -r[4])[:5]
)
slowest_cpp_run = ", ".join(
    f"{name} {fmt_secs(run_s)}"
    for name, _, _, _, _, run_s in sorted((r for r in results if r[5] is not None), key=lambda r: -r[5])[:5]
)
cas = cas_summary(cas_stats_dir)
gh_out = os.environ.get("GITHUB_OUTPUT")
if gh_out and os.environ.get(CAS_DIR_ENV) and cas_stats(cas_stats_dir)["miss"] > 0:
    with open(gh_out, "a", encoding="utf-8") as fh:
        fh.write("cas_new_entries=true\n")
if failed:
    print(f"CPP20_OFFLINE_TESTS_FAILED ({cas}; slowest: {slowest}; slowest_cpp_run: {slowest_cpp_run})")
    sys.exit(1)
# This drift check runs in the POSIX offline gate only. Normalize CRLF for
# manual Windows runs. Never update the golden in CI.
fixture = "ui/scripts/fixtures/rail_in_place_sequences.json"
rail_test = os.path.join(gate_dir, "rail_in_place_policy_test")
generated = subprocess.check_output([rail_test, "--dump-fixture"], timeout=30)
generated = generated.replace(b"\r\n", b"\n")
json.loads(generated)  # Reject malformed output even if the fixture was just regenerated.
with open(os.path.join(root, fixture), "rb") as expected:
    if generated != expected.read().replace(b"\r\n", b"\n"):
        sys.exit(f"Rail policy fixture drift. Review and regenerate from the repo root: "
                 f"clang++ -std=c++20 -Iengine/overlay ui/scripts/rail_in_place_policy_test.cc "
                 f"-o rail_test && ./rail_test --dump-fixture > {fixture}")
print("RAIL_SEQUENCE_FIXTURE_OK")
if os.environ.get(CAS_DIR_ENV) and os.environ.get(CAS_PRUNE_ENV) == "1":
    removed_m, removed_b, kept = cas_prune_unused(os.environ[CAS_DIR_ENV], cas_stats_dir)
    cas += f" pruned={removed_m}/{removed_b} kept={kept / 1048576:.1f}MB"
miss_reasons = cas_miss_summary(cas_stats_dir)
if miss_reasons:
    cas += f"; {miss_reasons}"
print(f"CPP20_OFFLINE_TESTS_OK: {unit_count}/{unit_count} passed (auto-discovered, {workers}-way parallel; {cas}; slowest: {slowest}; slowest_cpp_run: {slowest_cpp_run})")
PY
fi
if [ "$STEPS" = offline ]; then
  exit 0
fi

BUILD_ONLY="${ZAN_NATIVE_UI_BUILD_ONLY:-0}"
if [ "$BUILD_ONLY" != "0" ] && [ "$BUILD_ONLY" != "1" ]; then
  echo "ERROR: ZAN_NATIVE_UI_BUILD_ONLY=$BUILD_ONLY is not 0 or 1" >&2
  exit 1
fi
if [ "$BUILD_ONLY" = "1" ] && { [ "${GITHUB_EVENT_NAME:-}" != "workflow_dispatch" ] || [ "$STEPS" != "macos" ]; }; then
  echo "ERROR: ZAN_NATIVE_UI_BUILD_ONLY=1 is restricted to workflow_dispatch --macos-only" >&2
  exit 1
fi

# Internal state only; never honor an external env var for early zan_shell overlap.
zan_shell_early_pid=""
zan_early_nice=0
_zse_child=""

run_maybe_nice() {
  if [ "${zan_early_nice:-0}" = 1 ]; then
    local _rc=0
    nice -n 10 "$@" &
    _zse_child=$!
    wait "$_zse_child" || _rc=$?
    _zse_child=""
    return "$_rc"
  else
    "$@"
  fi
}

# Only this branch writes to the Pion cache once the production library is ready.
test_ui_package() {
  local pkg="$1" inv_out="${2:-}"
  local -a cmd
  if [ -n "${ZAN_REACH_DIR:-}" ]; then
    cmd=(python3 -B ui/scripts/pion_reach_cache.py "$PIONC" "$pkg")
  else
    cmd=("$PIONC" test "ui/packages/$pkg")
  fi
  if [ -n "$inv_out" ]; then
    cmd=(env "ZAN_RUNTIME_INVENTORY_OUT=$inv_out" "${cmd[@]}")
  fi
  run_maybe_nice "${cmd[@]}"
}

t_ms() { perl -MTime::HiRes=time -e 'printf "%d\n", time()*1000' 2>/dev/null || echo $(( SECONDS * 1000 )); }

run_zan_shell_and_trace() {
  local label="${1:-}" suffix="" _t _inv=""
  [ -z "$label" ] || suffix=" ($label)"
  [ "${ZAN_BUILD_TRACE:-0}" != 1 ] || _inv="$SELF_DIR/inventory.tsv"
  _t="$(t_ms)"
  test_ui_package zan_shell "$_inv"
  echo "[timing] pion_test_zan_shell: $(( $(t_ms) - _t ))ms${suffix}"
  if [ "${ZAN_BUILD_TRACE:-0}" = 1 ]; then
    _t="$(t_ms)"
    run_maybe_nice python3 -B ui/scripts/real_browser/build_trace.py --inventory "$SELF_DIR/inventory.tsv"
    echo "[timing] pion_test_build_trace: $(( $(t_ms) - _t ))ms${suffix}"
  fi
}

run_pion_tests() {
  local _t
  _t="$(t_ms)"
  (cd "$ROOT" && test_ui_package shell_ui)
  echo "[timing] pion_test_shell_ui: $(( $(t_ms) - _t ))ms"
  if [ -z "$zan_shell_early_pid" ]; then
    (cd "$ROOT" && run_zan_shell_and_trace "")
  fi
  if [ "${ZAN_RUN_UPDATER_TESTS:-0}" = 1 ]; then
    _t="$(t_ms)"
    (cd "$ROOT" && "$PIONC" test --locked --json updater/pion)
    echo "[timing] pion_test_updater_pion: $(( $(t_ms) - _t ))ms"
  fi
}

if [ "$(uname -s)" != Darwin ]; then
  ZAN_BUILD_TRACE=0 run_pion_tests
else
  mkdir -p "$ROOT/ui/out"
  DYLIB="$ROOT/ui/out/libzan_remote.dylib"
  GPU="$ROOT/ui/out/libzan_invar_gpu.dylib"
  LEAK_BIN="$(mktemp -t zan_appkit_leak_gate.XXXXXX)"
  SELF_DIR="$(mktemp -d -t zan_leak_self_check.XXXXXX)"
  # Drain all background jobs before removing scratch dirs, even on early failure.
  # Pion git/checkouts/*.ro dirs are 0555/0444; restore u+w on our clone before rm -rf so non-root runners clean cleanly.
  stop_zan_shell_early() {
    local pid="${zan_shell_early_pid:-}"
    case "$pid" in
      ''|*[!0-9]*|0) ;;
      *)
        kill -TERM "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
        zan_shell_early_pid=""
        ;;
    esac
  }
  cleanup_cas_clone() {
    local clone="$SELF_DIR/pion-cas-zan-shell"
    if [ -d "$clone" ] && [ ! -L "$clone" ]; then
      chmod -R u+w "$clone" || echo "WARN: chmod -R u+w failed for $clone" >&2
    fi
    if [ -e "$clone" ] || [ -L "$clone" ]; then
      rm -rf "$clone" || echo "WARN: rm -rf failed for $clone" >&2
    fi
  }
  trap 'stop_zan_shell_early; exit 143' TERM
  trap 'stop_zan_shell_early; exit 130' INT
  trap 'stop_zan_shell_early; wait 2>/dev/null || true; cleanup_cas_clone; rm -rf "$GATE_DIR" "$LEAK_BIN" "$SELF_DIR"' EXIT

  # On macOS CI (--macos-only skips step 1b), auto-discover and run all arc_import_*_test.cc harnesses
  # (including real Chrome v10+v11 CommonCrypto+sqlite3, Safari CoreFoundation, and header-compat suites)
  # plus all Darwin-gated *_test.py harnesses (mac_window_buttons, popup_host, popup_pointer, multiprofile_ux,
  # zan_invar_bridge_lease) skipped or partially skipped on Linux --offline-only. They need none of the builds
  # below, so they run beside them in bounded parallel (preserving exact flags and deterministic output order)
  # and are drained before the leak measurement.
  ARC_IMPORT_PID=""
  UPDATE_WINDOW_PID=""
  if [ "$STEPS" = macos ] && [ "$BUILD_ONLY" != "1" ]; then
    if [ -n "${ZAN_UPDATE_WINDOW_SMOKE_BIN:-}" ]; then
      bash "$ROOT/installer/ui/tests/update_window_bundle_smoke.sh" "$ZAN_UPDATE_WINDOW_SMOKE_BIN" \
        >"$SELF_DIR/update-window-smoke.out" 2>&1 &
      UPDATE_WINDOW_PID=$!
    fi
    ROOT="$ROOT" CXX="${CXX:-clang++}" SELF_DIR="$SELF_DIR" python3 - <<'PY' >"$SELF_DIR/arc-import.out" 2>&1 &
import glob, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root = os.environ["ROOT"]
cxx = os.environ["CXX"]
self_dir = os.environ["SELF_DIR"]
sys.path.insert(0, os.path.join(root, "ui", "scripts"))
from cpp_host_harness import PCH_DIR_ENV, cas_build
os.environ.setdefault(PCH_DIR_ENV, os.path.join(self_dir, "pch"))

base = [
    cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wunsafe-buffer-usage",
    "-fsanitize=address,undefined", "-fno-omit-frame-pointer", f"-I{root}/engine/overlay",
]
DARWIN_PY_RE = re.compile(
    r"""(?:sys\.platform\s*[!=]=\s*["']darwin["']"""
    r"""|platform\.system\(\)\s*[!=]=\s*["']Darwin["']"""
    r"""|sys_name\s*[!=]=\s*["']Darwin["'])"""
)

def darwin_cc_libs(src_path):
    with open(src_path, encoding="utf-8", errors="replace") as fh:
        txt = fh.read()
    libs = []
    if re.search(r"^\s*#\s*include\s*<sqlite3\.h>", txt, re.M):
        libs.append("-lsqlite3")
    if re.search(r"^\s*#\s*include\s*<CoreFoundation/", txt, re.M):
        libs.extend(["-framework", "CoreFoundation"])
    return libs

cc_suites = [
    ("cc", os.path.basename(src)[:-3], src, darwin_cc_libs(src))
    for src in sorted(glob.glob(f"{root}/ui/scripts/arc_import_*_test.cc"))
]
py_suites = []
for script in sorted(glob.glob(f"{root}/ui/scripts/*_test.py")):
    base_name = os.path.basename(script)
    if base_name == "native_ci_test.py":
        continue
    with open(script, encoding="utf-8", errors="replace") as fh:
        if DARWIN_PY_RE.search(fh.read()):
            py_suites.append(("py", base_name[:-3], script, []))

suites = cc_suites + py_suites

def capture(cmd):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=180)
    return proc.returncode, proc.stdout or ""

def run_one(item):
    kind, name, path, libs = item
    if kind == "py":
        rc, out = capture([sys.executable, path])
        return name, rc, out
    out_bin = os.path.join(self_dir, name)
    cmd = [*base, path, *libs, "-o", out_bin]
    rc, out, _ = cas_build(cmd, out_bin, run=capture)
    if rc != 0:
        return name, rc, out
    rc2, out2 = capture([out_bin])
    return name, rc2, out + out2

workers = max(1, min(os.cpu_count() or 2, 2))
indexed = list(enumerate(suites))
with ThreadPoolExecutor(max_workers=workers) as pool:
    # Start the largest harnesses first so they do not tail-run alone on one core.
    futures = {
        idx: pool.submit(run_one, item)
        for idx, item in sorted(indexed, key=lambda pair: -os.path.getsize(pair[1][2]))
    }
    results = [futures[idx].result() for idx in range(len(suites))]

failed = False
for name, rc, out in results:
    if out:
        sys.stdout.write(out)
        sys.stdout.flush()
    if rc != 0:
        sys.stderr.write(f"ERROR: {name} failed with exit code {rc}\n")
        failed = True
if failed:
    sys.exit(1)
print(f"MACOS_OFFLINE_TESTS_OK: {len(cc_suites)} arc_import C++ + {len(py_suites)} Darwin Python passed")
PY
    ARC_IMPORT_PID=$!
  fi

  # A cold GPU checkout runs pionc fetch from zan_shell. Finish that cache write before parallel builds start.
  T_GPU_RESOLVE_MS="$(t_ms)"
  (
    PIONC="$PIONC" python3 -B "$ROOT/ui/scripts/build-win-gpu.py" --resolve-gpu-native-dir >/dev/null
  )
  echo "[timing] gpu_native_resolve: $(( $(t_ms) - T_GPU_RESOLVE_MS ))ms"

  # sync-five-scopes-mac workflow_dispatch only consumes the staged dylibs (+ trace dylib when ZAN_BUILD_TRACE=1).
  if [ "$BUILD_ONLY" = "1" ]; then
    T_BO_MS="$(t_ms)"
    (
      set -euo pipefail
      PIONC="$PIONC" bash "$ROOT/ui/scripts/build-mac-gpu.sh"
      exports="$(nm -gjU "$GPU")"
      [[ "$exports" == $'_zan_gpu_v1\n_zan_gpu_v2' ]] || { echo "Unexpected GPU exports: $exports" >&2; exit 1; }
    ) >"$SELF_DIR/mac-gpu.out" 2>&1 &
    GPU_PID=$!
    T_REMOTE_BUILD_MS="$(t_ms)"
    REMOTE_RC=0
    PIONC="$PIONC" bash "$ROOT/ui/scripts/build-mac-remote.sh" || REMOTE_RC=$?
    echo "[timing] build_mac_remote: $(( $(t_ms) - T_REMOTE_BUILD_MS ))ms (rc=$REMOTE_RC)"
    GPU_RC=0
    wait "$GPU_PID" || GPU_RC=$?
    cat "$SELF_DIR/mac-gpu.out" 2>/dev/null || true
    if [ "$REMOTE_RC" != 0 ] || [ "$GPU_RC" != 0 ]; then
      echo "ERROR: build-only failed (remote exit $REMOTE_RC, gpu exit $GPU_RC)" >&2
      exit 1
    fi
    if [ "${ZAN_BUILD_TRACE:-0}" = "1" ]; then
      T_TRACE_MS="$(t_ms)"
      (cd "$ROOT" && PIONC="$PIONC" python3 -B "$ROOT/ui/scripts/real_browser/build_trace.py")
      echo "[timing] pion_test_build_trace: $(( $(t_ms) - T_TRACE_MS ))ms (build-only)"
    fi
    echo "[timing] native_ui_build_only: $(( $(t_ms) - T_BO_MS ))ms"
    exit 0
  fi

  # Build and verify libzan_invar_gpu.dylib alongside the independent remote/shell cdylibs and AppKit harnesses.
  (
    set -euo pipefail
    PIONC="$PIONC" bash "$ROOT/ui/scripts/build-mac-gpu.sh"
    exports="$(nm -gjU "$GPU")"
    [[ "$exports" == $'_zan_gpu_v1\n_zan_gpu_v2' ]] || { echo "Unexpected GPU exports: $exports" >&2; exit 1; }
    ZAN_MAC_GPU_DEFER_PROBE="$SELF_DIR/mac_gpu_probe" bash "$ROOT/ui/scripts/mac_gpu_test.sh" "$GPU"
  ) >"$SELF_DIR/mac-gpu.out" 2>&1 &
  GPU_PID=$!

  # The leak-gate harness and all 7 remote_test.sh harnesses only dlopen dylibs at run time,
  # so compile/link them alongside the remote and GPU dylib builds (caching object compiles only).
  (
    set -euo pipefail
    cd "$ROOT"
    python3 -B ui/scripts/cpp_host_harness.py --cas-compile -o "$SELF_DIR/appkit_leak_gate.o" -- \
      clang -fobjc-arc -O2 -Iengine/overlay/chrome/browser/ui/zan \
      -c ui/scripts/appkit_leak_gate.m -o "$SELF_DIR/appkit_leak_gate.o"
    clang -fobjc-arc -O2 "$SELF_DIR/appkit_leak_gate.o" -framework Cocoa -framework QuartzCore -o "$LEAK_BIN"
  ) &
  LEAK_CC=$!
  bash "$ROOT/ui/scripts/remote_test.sh" --build-only "$SELF_DIR/remote-harnesses" \
    >"$SELF_DIR/remote-build.out" 2>&1 &
  REMOTE_BUILD_PID=$!

  # Keep Pion builds strictly serial so PION_CACHE_DIR has a single writer.
  T_REMOTE_BUILD_MS="$(t_ms)"
  REMOTE_RC=0
  PIONC="$PIONC" bash "$ROOT/ui/scripts/build-mac-remote.sh" || REMOTE_RC=$?
  T_CC_WAIT_MS="$(t_ms)"
  echo "[timing] build_mac_remote: $(( T_CC_WAIT_MS - T_REMOTE_BUILD_MS ))ms (rc=$REMOTE_RC)"
  LEAK_CC_RC=0
  wait "$LEAK_CC" || LEAK_CC_RC=$?
  REMOTE_BUILD_RC=0
  wait "$REMOTE_BUILD_PID" || REMOTE_BUILD_RC=$?
  echo "[timing] harness_cc_tail: $(( $(t_ms) - T_CC_WAIT_MS ))ms (remote_build_rc=$REMOTE_BUILD_RC)"
  if [ "$REMOTE_BUILD_RC" != 0 ]; then
    cat "$SELF_DIR/remote-build.out" 2>/dev/null || true
  fi
  if [ "$REMOTE_RC" != 0 ] || [ "$LEAK_CC_RC" != 0 ] || [ "$REMOTE_BUILD_RC" != 0 ]; then
    echo "ERROR: build failed (remote exit $REMOTE_RC, appkit_leak_gate.m exit $LEAK_CC_RC, remote_test --build-only exit $REMOTE_BUILD_RC)" >&2
    exit 1
  fi

  # 4. Leak gate: a surface attached and detached gives its memory back (appkit_leak_gate.m says how it is judged).
  #    The long form (stretches of 400 rounds against 3 KB a round) runs after the short one when this branch
  #    changes one of LEAK_LONG_PATHS, and when that cannot be told (no merge base with origin/main here). It does
  #    not stand in for the short one: the smallest stretch is judged, and a step down that a 60-round stretch stays
  #    clear of can sink a 400-round one under its limit. Both run in the same process for each surface
  #    (ZAN_LEAK_BOTH=1): the short form first, then the long one on the same warm window. ZAN_LEAK_LONG=1 or 0 says
  #    so outright (CI does, from its changed paths).
  #    ZAN_LEAK_SELF_CHECK (0 or 1) overrides whether the 16 appkit_leak_gate self-checks run; when unset, they run
  #    on workflow_dispatch (including release.yml dry-runs on main), when origin/main diff hits LEAK_SELF_CHECK_PATHS,
  #    or (without a merge-base) when LEAK_LONG=1.
  #    ZAN_LEAK_GATE (0 or 1) overrides whether phys_footprint measurement runs; when unset, pull_request/merge_group/push
  #    default to LEAK_LONG (skipping noisy short-only VM runs on routine UI changes while still compiling
  #    appkit_leak_gate.m), while schedule, workflow_dispatch (including release.yml), and local runs default to 1.
  resolve_leak_gate_policy

  # On non-main GitHub Actions PR/MQ/dispatch Darwin runs (where pion-cas is never saved), APFS CoW-clone
  # PION_CACHE_DIR right after emit_cdylib finishes (zero 3-core contention with build-mac-remote, GPU,
  # clang harnesses, or emit_cdylib) and run single-core zan_shell (plus build_trace.py when due) at
  # nice -n 10 beside run_pion_tests, remote_test.sh, and remote_gpu_replay while keeping the real
  # PION_CACHE_DIR single-writer.
  case "${GITHUB_EVENT_NAME:-}" in
    pull_request|merge_group|workflow_dispatch) _zan_early_event=1 ;;
    *) _zan_early_event=0 ;;
  esac
  if [ "${CI:-}" = "true" ] && [ "${GITHUB_ACTIONS:-}" = "true" ] \
    && [ "${GITHUB_REF:-}" != "refs/heads/main" ] && [ "$_zan_early_event" = 1 ] \
    && [ -n "${PION_CACHE_DIR:-}" ] && [ -d "$PION_CACHE_DIR" ]; then
    T_CLONE_MS="$(t_ms)"
    if cp -cR "$PION_CACHE_DIR" "$SELF_DIR/pion-cas-zan-shell"; then
      echo "[timing] zan_shell_cas_clone: $(( $(t_ms) - T_CLONE_MS ))ms"
      (
        set -euo pipefail
        cd "$ROOT"
        export PION_CACHE_DIR="$SELF_DIR/pion-cas-zan-shell"
        zan_early_nice=1
        _zse_child=""
        _zse_stop() {
          case "${_zse_child:-}" in
            ''|*[!0-9]*|0) ;;
            *)
              kill -TERM "$_zse_child" 2>/dev/null || true
              wait "$_zse_child" 2>/dev/null || true
              _zse_child=""
              ;;
          esac
        }
        trap '_zse_stop; exit 143' TERM
        trap '_zse_stop; exit 130' INT
        trap '_zse_stop' EXIT
        run_zan_shell_and_trace early
      ) >"$SELF_DIR/zan-shell.out" 2>&1 &
      zan_shell_early_pid=$!
    else
      cleanup_cas_clone
      echo "[timing] zan_shell_cas_clone: failed after $(( $(t_ms) - T_CLONE_MS ))ms (falling back to serial)"
    fi
  fi

  # Overlap Pion tests and the 16 leak-gate self-checks,
  # then drain every background job before entering the formal leak measurement below.
  run_pion_tests >"$SELF_DIR/pion-tests.out" 2>&1 &
  PION_TEST_PID=$!

  #    First that the gate can fail, in a few rounds each: a setting that is not valid, a memory reading that fails
  #    (named by surface and stretch), and memory kept on one surface, which must fail that surface and no other.
  #    The 12 instant arg-validation checks run side by side; the 4 dlopen/Cocoa-window checks run in bounded pairs
  #    (max 2 at a time) inside one background subshell so they overlap with appkit_smoke and remote_test.sh without
  #    blocking remote_test.sh or flooding a 3-core runner with Metal processes. (One at a time they outlast
  #    remote_test.sh and the GPU replay, and the job waits for them.)
  SELF_CHECKS=()
  if [ "$LEAK_SELF_CHECK" = "1" ]; then
    leak_gate_write_want() { # <n> <exit code> <what its one FAIL line must hold> <settings...>
      printf '%s\n%s\n%s\n' "$2" "$3" "${*:4}" >"$SELF_DIR/$1.want"
    }
    leak_gate_run_one() { # <n> <settings...>
      local n="$1" rc=0
      shift
      # (ZAN_LEAK_SURFACE=, ZAN_LEAK_LONG= and ZAN_LEAK_BOTH= first: one set outside, as CI sets ZAN_LEAK_LONG, would
      # change what a check measures, and it could pass or fail for that)
      env ZAN_LEAK_SURFACE= ZAN_LEAK_LONG= ZAN_LEAK_BOTH= "$@" "$LEAK_BIN" "$DYLIB" >"$SELF_DIR/$n.out" 2>&1 || rc=$?
      echo "$rc" >"$SELF_DIR/$n.rc"
    }
    leak_gate_fails() { # <exit code> <what its one FAIL line must hold> <settings...>
      local n="${#SELF_CHECKS[@]}"
      leak_gate_write_want "$n" "$@"
      leak_gate_run_one "$n" "${@:3}" &
      SELF_CHECKS+=("$!")
    }
    leak_gate_fails 2 'ZAN_LEAK_STRETCH=oops is not' ZAN_LEAK_STRETCH=oops ZAN_LEAK_WARM=0
    leak_gate_fails 2 'ZAN_LEAK_STRETCH=0 is not' ZAN_LEAK_STRETCH=0
    leak_gate_fails 2 'ZAN_LEAK_LIMIT_KB=0 is not' ZAN_LEAK_LIMIT_KB=0
    leak_gate_fails 2 'ZAN_LEAK_LONG=yes is not' ZAN_LEAK_LONG=yes
    leak_gate_fails 2 'ZAN_LEAK_SURFACE=bogus is not' ZAN_LEAK_SURFACE=bogus
    leak_gate_fails 2 'ZAN_LEAK_SELFTEST_SURFACE=overlay is not measured with ZAN_LEAK_SURFACE=toast' \
      ZAN_LEAK_SURFACE=toast ZAN_LEAK_SELFTEST_SURFACE=overlay ZAN_LEAK_SELFTEST_KB=4096
    #    (the limit out of reach here: a surface over it is measured a second time, and at one round a stretch the
    #    sidebar often is, which would put the seventh reading in the sidebar's second measurement, not the overlay's first)
    leak_gate_write_want 6 5 'overlay: the process'"'"'s memory could not be read after stretch 2 of measurement 1' \
      ZAN_LEAK_WARM=1 ZAN_LEAK_STRETCH=1 ZAN_LEAK_LIMIT_KB=1000000 ZAN_LEAK_SELFTEST_BLIND=7
    leak_gate_write_want 7 80 "sidebar keeps at least" ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
      ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="sidebar"
    leak_gate_write_want 8 80 "overlay keeps at least" ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
      ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="overlay"
    leak_gate_write_want 9 80 "toast keeps at least" ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
      ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="toast"
    (
      _cur="" # the checks running now, "<n>:<pid> ..."
      _launching=0
      _stop_rc=""
      _sc_stop() {
        trap '' TERM INT
        local e p
        for e in $_cur; do
          p="${e#*:}"
          if [ -n "$p" ] && [ "$p" -gt 0 ] 2>/dev/null; then kill "$p" 2>/dev/null || true; fi
        done
        for e in $_cur; do
          p="${e#*:}"
          if [ -n "$p" ] && [ "$p" -gt 0 ] 2>/dev/null; then wait "$p" 2>/dev/null || true; fi
        done
        _cur=""
      }
      _sc_on_sig() {
        if [ "$_launching" = 1 ]; then
          _stop_rc="$1"
          return 0
        fi
        _sc_stop
        exit "$1"
      }
      _sc_start() { # <n> <settings...>
        local n="$1"
        shift
        _launching=1
        env ZAN_LEAK_SURFACE= ZAN_LEAK_LONG= ZAN_LEAK_BOTH= "$@" "$LEAK_BIN" "$DYLIB" >"$SELF_DIR/$n.out" 2>&1 &
        _cur="${_cur:+$_cur }$n:$!"
        _launching=0
        if [ -n "$_stop_rc" ]; then
          _sc_stop
          exit "$_stop_rc"
        fi
      }
      _sc_join() {
        local e rc
        for e in $_cur; do
          rc=0
          wait "${e#*:}" || rc=$?
          _cur="${_cur#"$e"}"
          _cur="${_cur# }"
          echo "$rc" >"$SELF_DIR/${e%%:*}.rc"
        done
      }
      trap '_sc_stop' EXIT
      trap '_sc_on_sig 143' TERM
      trap '_sc_on_sig 130' INT
      _sc_start 6 ZAN_LEAK_WARM=1 ZAN_LEAK_STRETCH=1 ZAN_LEAK_LIMIT_KB=1000000 ZAN_LEAK_SELFTEST_BLIND=7
      _sc_start 7 ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
        ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="sidebar"
      _sc_join
      _sc_start 8 ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
        ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="overlay"
      _sc_start 9 ZAN_LEAK_WARM=4 ZAN_LEAK_STRETCH=4 ZAN_LEAK_LIMIT_KB=1000 \
        ZAN_LEAK_SELFTEST_KB=4096 ZAN_LEAK_SELFTEST_SURFACE="toast"
      _sc_join
    ) &
    SELF_CHECKS+=("$!" "" "" "")
    leak_gate_fails 2 'ZAN_LEAK_BOTH=yes is not' ZAN_LEAK_BOTH=yes
    leak_gate_fails 2 'ZAN_LEAK_BOTH=1 cannot be combined with' ZAN_LEAK_BOTH=1 ZAN_LEAK_LONG=1
    leak_gate_fails 2 'ZAN_LEAK_BOTH=1 cannot be combined with' ZAN_LEAK_BOTH=1 ZAN_LEAK_STRETCH=10
    leak_gate_fails 2 'ZAN_LEAK_BOTH=1 cannot be combined with' ZAN_LEAK_BOTH=1 ZAN_LEAK_LIMIT_KB=5
    leak_gate_fails 2 'ZAN_LEAK_SELFTEST_SURFACE=sidebar is not measured with ZAN_LEAK_SURFACE=sidebar_rail' \
      ZAN_LEAK_SURFACE=sidebar_rail ZAN_LEAK_SELFTEST_SURFACE=sidebar ZAN_LEAK_SELFTEST_KB=4096
    leak_gate_fails 2 'ZAN_LEAK_SELFTEST_KB=4096 is not measured with ZAN_LEAK_SURFACE=sidebar_rail' \
      ZAN_LEAK_SURFACE=sidebar_rail ZAN_LEAK_SELFTEST_KB=4096
  fi

  # remote_test.sh only needs libzan_invar_gpu.dylib for its final replay step; defer that replay until GPU_PID finishes.
  T_RT_MS="$(t_ms)"
  REMOTE_TEST_RC=0
  ZAN_REMOTE_DEFER_GPU_DIR="$SELF_DIR/remote-gpu" ZAN_REMOTE_HARNESS_DIR="$SELF_DIR/remote-harnesses" ZAN_REMOTE_DEFER_PRESENT="$SELF_DIR/little_zan_present_test" bash "$ROOT/ui/scripts/remote_test.sh" || REMOTE_TEST_RC=$?
  [ -z "${T_RT_MS:-}" ] || echo "[timing] remote_test: $(( $(t_ms) - T_RT_MS ))ms (rc=$REMOTE_TEST_RC)"

  # Ensure libzan_invar_gpu.dylib build + export check + mac_gpu_test.sh succeeded before running the deferred remote GPU
  # replay, and always drain GPU_PID + print mac-gpu.out even when remote_test.sh failed first.
  [ -z "${T_RT_MS:-}" ] || T_GPU_TAIL_MS="$(t_ms)"
  GPU_RC=0
  wait "$GPU_PID" || GPU_RC=$?
  [ -z "${T_GPU_TAIL_MS:-}" ] || echo "[timing] mac_gpu_tail: $(( $(t_ms) - T_GPU_TAIL_MS ))ms (rc=$GPU_RC)"
  cat "$SELF_DIR/mac-gpu.out" 2>/dev/null || true
  if [ "$REMOTE_TEST_RC" != 0 ]; then
    echo "ERROR: remote_test.sh failed (exit $REMOTE_TEST_RC)" >&2
  fi
  if [ "$GPU_RC" != 0 ]; then
    echo "ERROR: mac GPU build/test failed (exit $GPU_RC)" >&2
  fi
  if [ "$REMOTE_TEST_RC" != 0 ]; then
    exit "$REMOTE_TEST_RC"
  fi
  if [ "$GPU_RC" != 0 ]; then
    exit "$GPU_RC"
  fi
  if [ ! -f "$SELF_DIR/remote-gpu/skipped" ]; then
    if [ ! -x "$SELF_DIR/remote-gpu/host" ] || [ ! -x "$SELF_DIR/remote-gpu/gpu" ]; then
      echo "ERROR: remote_test.sh did not stage deferred remote GPU replay binaries" >&2
      exit 1
    fi
    T_REPLAY_MS="$(t_ms)"
    "$SELF_DIR/remote-gpu/host" "$ROOT/ui/out/libzan_remote.dylib" "$SELF_DIR/remote-gpu/gpu" "$GPU"
    echo "[timing] remote_gpu_replay: $(( $(t_ms) - T_REPLAY_MS ))ms"
  fi

  if [ "$LEAK_SELF_CHECK" = "1" ]; then
    T_SC_MS="$(t_ms)"
    SELF_FAILED=0
    for n in "${!SELF_CHECKS[@]}"; do
      [ -z "${SELF_CHECKS[$n]}" ] || wait "${SELF_CHECKS[$n]}" || true
      { read -r want; read -r text; read -r settings; } <"$SELF_DIR/$n.want"
      rc="$(cat "$SELF_DIR/$n.rc" 2>/dev/null || echo none)"
      out="$(cat "$SELF_DIR/$n.out" 2>/dev/null || true)"
      if [ "$rc" != "$want" ] || [ "$(grep -c '^FAIL: ' <<<"$out")" != "1" ] || ! grep -qF -- "FAIL: Leak gate: $text" <<<"$out"; then
        echo "ERROR: leak gate self-check: with $settings it exited $rc (want $want, and one FAIL line holding '$text'):" >&2
        echo "$out" >&2
        SELF_FAILED=1
      fi
    done
    if [ "$SELF_FAILED" != 0 ]; then
      exit 1
    fi
    if [ "${#SELF_CHECKS[@]}" != 16 ]; then
      echo "ERROR: leak gate self-check: ${#SELF_CHECKS[@]} checks ran, want 16" >&2
      exit 1
    fi
    echo "LEAK_GATE_SELF_CHECK_OK: 16/16 failed as they must"
    echo "[timing] leak_self_check_tail: $(( $(t_ms) - T_SC_MS ))ms"
  else
    echo "LEAK_GATE_SELF_CHECK_SKIPPED: $LEAK_SELF_CHECK_REASON"
  fi

  # Drain Pion tests and the arc_import tests completely before formal leak measurements (0 background
  # jobs allowed).
  T_PION_MS="$(t_ms)"
  PION_TEST_RC=0
  wait "$PION_TEST_PID" || PION_TEST_RC=$?
  echo "[timing] pion_tests_tail: $(( $(t_ms) - T_PION_MS ))ms (rc=$PION_TEST_RC)"
  cat "$SELF_DIR/pion-tests.out" 2>/dev/null || true
  if [ -n "$zan_shell_early_pid" ]; then
    T_ZSH_MS="$(t_ms)"
    ZAN_SHELL_RC=0
    wait "$zan_shell_early_pid" || ZAN_SHELL_RC=$?
    zan_shell_early_pid=""
    echo "[timing] zan_shell_early_tail: $(( $(t_ms) - T_ZSH_MS ))ms (rc=$ZAN_SHELL_RC)"
    cat "$SELF_DIR/zan-shell.out" 2>/dev/null || true
    if [ "$PION_TEST_RC" = 0 ] && [ "$ZAN_SHELL_RC" != 0 ]; then
      echo "ERROR: early zan_shell Pion tests failed (exit $ZAN_SHELL_RC)" >&2
      exit "$ZAN_SHELL_RC"
    fi
  fi
  if [ "$PION_TEST_RC" != 0 ]; then
    echo "ERROR: Pion tests failed (exit $PION_TEST_RC)" >&2
    exit "$PION_TEST_RC"
  fi
  if [ -n "$ARC_IMPORT_PID" ]; then
    T_ARC_MS="$(t_ms)"
    ARC_IMPORT_RC=0
    wait "$ARC_IMPORT_PID" || ARC_IMPORT_RC=$?
    echo "[timing] arc_import_tail: $(( $(t_ms) - T_ARC_MS ))ms (rc=$ARC_IMPORT_RC)"
    cat "$SELF_DIR/arc-import.out" 2>/dev/null || true
    if [ "$ARC_IMPORT_RC" != 0 ]; then
      echo "ERROR: macOS offline tests failed (exit $ARC_IMPORT_RC)" >&2
      exit "$ARC_IMPORT_RC"
    fi
  fi
  if [ -n "$UPDATE_WINDOW_PID" ]; then
    T_UW_MS="$(t_ms)"
    UPDATE_WINDOW_RC=0
    wait "$UPDATE_WINDOW_PID" || UPDATE_WINDOW_RC=$?
    echo "[timing] update_window_tail: $(( $(t_ms) - T_UW_MS ))ms (rc=$UPDATE_WINDOW_RC)"
    cat "$SELF_DIR/update-window-smoke.out" 2>/dev/null || true
    if [ "$UPDATE_WINDOW_RC" != 0 ]; then
      echo "ERROR: update window bundle smoke failed (exit $UPDATE_WINDOW_RC)" >&2
      exit "$UPDATE_WINDOW_RC"
    fi
  fi
  # little_zan_present_test asserts global WindowServer key-window focus and cross-process Z-order
  # (CGWindowListCopyWindowInfo / PutOthersBack), so run it solo once every concurrent AppKit test has drained.
  T_PRESENT_MS="$(t_ms)"
  "$SELF_DIR/little_zan_present_test"
  echo "[timing] little_zan_present_test: $(( $(t_ms) - T_PRESENT_MS ))ms"
  # mac_gpu_test.mm commits an MTLSharedEvent-gated command buffer that can trip Apple Paravirtual's
  # GPU watchdog (kIOGPUCommandBufferCallbackErrorHang, exit 134) if run concurrently with AppKit/Metal
  # smoke and leak-gate processes on a 3-core runner. Run the precompiled probe solo once they drain.
  T_PROBE_MS="$(t_ms)"
  MAC_GPU_PROBE_RC=0
  "$SELF_DIR/mac_gpu_probe" "$GPU" || MAC_GPU_PROBE_RC=$?
  echo "[timing] mac_gpu_probe: $(( $(t_ms) - T_PROBE_MS ))ms (rc=$MAC_GPU_PROBE_RC)"
  if [[ "$MAC_GPU_PROBE_RC" == 77 && "${GITHUB_ACTIONS:-}" == true ]]; then
    MAC_GPU_PROBE_RC=0
  fi
  if [ "$MAC_GPU_PROBE_RC" != 0 ]; then
    echo "ERROR: mac GPU probe failed (exit $MAC_GPU_PROBE_RC)" >&2
    exit "$MAC_GPU_PROBE_RC"
  fi
  #    Then the real measurement, across 3 concurrent slots matching 3-core macos-15 (no wait -n for Bash 3.2):
  #    phys_footprint is the process's own, so one surface's rounds are not in another's readings.
  #    Slot 1 runs sidebar_rail (4,440 frames); Slot 2 runs overlay (1,480); Slot 3 runs toast then sidebar (2,960).
  #    Once all 3 slots have ended, each surface's JSON line (and any FAIL line) is printed in turn, and any one
  #    that did not exit 0 fails this script with its exit code.
  run_leak_gate_parallel() { # <mode: 0 (the short form) or both (the short form, then the long one)>
    local mode="$1" surface n rc out pids=() measure_rc=0
    run_leak_one() {
      local s="$1" one_rc=0
      if [ "$mode" = both ]; then
        env ZAN_LEAK_LONG= ZAN_LEAK_BOTH=1 ZAN_LEAK_SURFACE="$s" "$LEAK_BIN" "$DYLIB" \
          >"$SELF_DIR/measure-$mode-$s.out" 2>&1 || one_rc=$?
      else
        env ZAN_LEAK_LONG=0 ZAN_LEAK_BOTH= ZAN_LEAK_SURFACE="$s" "$LEAK_BIN" "$DYLIB" \
          >"$SELF_DIR/measure-$mode-$s.out" 2>&1 || one_rc=$?
      fi
      echo "$one_rc" >"$SELF_DIR/measure-$mode-$s.rc"
    }
    (run_leak_one sidebar_rail) &
    pids+=("$!")
    (run_leak_one overlay) &
    pids+=("$!")
    (run_leak_one toast; run_leak_one sidebar) &
    pids+=("$!")
    for n in "${!pids[@]}"; do
      wait "${pids[$n]}" || true
    done
    for surface in sidebar overlay toast sidebar_rail; do
      rc="$(cat "$SELF_DIR/measure-$mode-$surface.rc" 2>/dev/null || echo none)"
      out="$(cat "$SELF_DIR/measure-$mode-$surface.out" 2>/dev/null || true)"
      [ -z "$out" ] || printf '%s\n' "$out"
      # (both forms judged, or the run fails: a long form that silently did not run would pass)
      if [ "$rc" = 0 ] && [ "$mode" = both ] && {
        ! grep -qF -- "\"limit_kb_per_round\":10,\"warm\":${ZAN_LEAK_WARM:-100},\"stretch\":60," <<<"$out" ||
          ! grep -qF -- "\"limit_kb_per_round\":3,\"warm\":${ZAN_LEAK_WARM:-100},\"stretch\":400," <<<"$out"
      }; then
        echo "ERROR: leak gate: $surface (ZAN_LEAK_BOTH=1) exited 0 without both the short form's and the long form's JSON line" >&2
        rc=1
      fi
      if [ "$rc" != 0 ]; then
        echo "ERROR: leak gate: $surface (mode $mode) exited $rc" >&2
        if [ "$measure_rc" = 0 ]; then
          case "$rc" in ''|*[!0-9]*) measure_rc=1 ;; *) measure_rc="$rc" ;; esac
        fi
      fi
    done
    if [ "$measure_rc" != 0 ]; then
      exit "$measure_rc"
    fi
  }
  if [ "$LEAK_GATE" = "1" ]; then
    T_LEAK_MS="$(t_ms)"
    if [ "$LEAK_LONG" = "1" ]; then
      run_leak_gate_parallel both
    else
      run_leak_gate_parallel 0
    fi
    echo "[timing] leak_gate_parallel(long=$LEAK_LONG): $(( $(t_ms) - T_LEAK_MS ))ms"
  else
    echo "[timing] leak_gate: skipped ($LEAK_GATE_SKIP_REASON)"
  fi
fi
