#!/usr/bin/env python3
"""Auto-discover and run independent Windows C++ (*_test.cc) and Python (*_test.py) UI test harnesses in parallel."""

from __future__ import annotations

from collections import deque
from collections.abc import Mapping
import argparse
import concurrent.futures
import glob
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

from cpp_host_harness import CAS_DIR_ENV, CAS_PRUNE_ENV, CAS_STATS_ENV, PCH_DIR_ENV, cas_build, cas_prune_unused, cas_summary, deadline_context, linker_flags, run_capture

EXTRA_CC_SRCS = {
    "profile_gate_test.cc": ["engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc"],
    "peek_motion_policy_test.cc": ["engine/overlay/chrome/browser/ui/zan/zan_peek_motion_policy.cc"],
}
WORKERS = 4
TIMEOUT_EXIT_CODE = 124
SUBTEST_TIMEOUT_ENV = "ZAN_WIN_SUBTEST_TIMEOUT_SECS"
DEFAULT_SUBTEST_TIMEOUT_SECS = 180.0
HEARTBEAT_ENV = "ZAN_WIN_TEST_HEARTBEAT_SECS"
DEFAULT_HEARTBEAT_SECS = 30.0
MAX_TIMEOUT_SECS = 86400.0
FAILURE_TAIL_LINES = 20
# Runs the zan-updater run_win_ci.py builds beside Lane A, so it waits for ZAN_PREBUILT_UPDATER_READY_FILE when set.
UPDATER_TEST = "updater_wire_parity_test.py"
_ORIG_SUBPROCESS_RUN = subprocess.run


def _resolve_float_env(
    env: Mapping[str, str] | None,
    key: str,
    default: float,
    *,
    allow_zero: bool = False,
) -> float:
    raw = (os.environ if env is None else env).get(key)
    if raw is None or not raw.strip():
        return default
    try:
        value = float(raw.strip())
    except ValueError as exc:
        kind = "non-negative" if allow_zero else "positive"
        raise ValueError(f"Invalid {key}={raw!r}: expected a {kind} finite number <= {int(MAX_TIMEOUT_SECS)}") from exc
    if not math.isfinite(value) or value < 0 or value > MAX_TIMEOUT_SECS or (not allow_zero and value <= 0):
        kind = "non-negative" if allow_zero else "positive"
        raise ValueError(f"Invalid {key}={raw!r}: expected a {kind} finite number <= {int(MAX_TIMEOUT_SECS)}")
    return value


def resolve_subtest_timeout(env: Mapping[str, str] | None = None) -> float:
    return _resolve_float_env(env, SUBTEST_TIMEOUT_ENV, DEFAULT_SUBTEST_TIMEOUT_SECS, allow_zero=False)


def resolve_heartbeat_secs(env: Mapping[str, str] | None = None) -> float:
    return _resolve_float_env(env, HEARTBEAT_ENV, DEFAULT_HEARTBEAT_SECS, allow_zero=True)


def resolve_workers(env: Mapping[str, str] | None = None) -> int:
    raw = (os.environ if env is None else env).get("ZAN_WIN_TEST_WORKERS")
    if raw is None or raw == "":
        return WORKERS
    try:
        value = int(raw.strip())
    except ValueError as exc:
        raise ValueError(f"Invalid ZAN_WIN_TEST_WORKERS={raw!r}: expected a positive integer") from exc
    if value <= 0:
        raise ValueError(f"Invalid ZAN_WIN_TEST_WORKERS={raw!r}: expected a positive integer")
    return value


def resolve_boost_workers(env: Mapping[str, str] | None, base_workers: int) -> int:
    raw = (os.environ if env is None else env).get("ZAN_WIN_TEST_BOOST_WORKERS")
    if raw is None or raw == "":
        return base_workers
    try:
        value = int(raw.strip())
    except ValueError as exc:
        raise ValueError(f"Invalid ZAN_WIN_TEST_BOOST_WORKERS={raw!r}: expected a positive integer") from exc
    if value <= 0:
        raise ValueError(f"Invalid ZAN_WIN_TEST_BOOST_WORKERS={raw!r}: expected a positive integer")
    return max(base_workers, value)


# The slowest harnesses, slowest first (measured on windows-2022: 22s down to 6s). Many are small Python
# files, so file size alone would start them late and one would run on alone after the others are done.
RUN_FIRST = (
    UPDATER_TEST,  # runs prebuilt zan-updater (or builds it where PIONC is set and run_win_ci.py prebuilt none)
    "native_ci_test.py",
    "zan_invar_bridge_lease_test.py",
    "drag_card_widget_test.py",
    "cpp_host_harness_test.py",
    "pion_panic_hook_test.py",
    "compact_header_policy_test.py",
    "store_io_test.py",
    "vts_hover_probe_test.py",
    "little_zan_host_test.py",
    "inset_corner_masks_test.py",
    "win_layout_policy_test.cc",
    "peek_lifecycle_test.py",
    "webview_drag_host_test.py",
    "tab_tearoff_host_test.py",
)


class CasBuild(list):
    """A compiler command (a list like any other) that goes through cpp_host_harness's CAS and writes `out`."""

    def __init__(self, cmd: list[str], out: str) -> None:
        super().__init__(cmd)
        self.out = out


def _capture(cmd: list[str], *, timeout: float | None = None) -> tuple[int, str]:
    if subprocess.run is not _ORIG_SUBPROCESS_RUN:
        proc = run_capture(cmd, prefix="zan_win_test_out_", runner=subprocess.run)
        return proc.returncode, proc.stdout or ""
    effective_timeout = resolve_subtest_timeout() if timeout is None else timeout
    try:
        proc = run_capture(cmd, prefix="zan_win_test_out_", timeout=effective_timeout)
        return proc.returncode, proc.stdout or ""
    except subprocess.TimeoutExpired as exc:
        partial = exc.output if isinstance(exc.output, str) else ""
        if partial and not partial.endswith("\n"):
            partial += "\n"
        cmd_str = " ".join(cmd)
        return TIMEOUT_EXIT_CODE, f"{partial}TIMEOUT: {cmd_str} exceeded {effective_timeout:.1f}s\n"


def run_cmds(cmds: list[list[str]], *, timeout: float | None = None) -> tuple[int, str, float]:
    started = time.monotonic()
    total_timeout = resolve_subtest_timeout() if timeout is None else timeout
    deadline = started + total_timeout
    chunks: list[str] = []
    rc = 0

    def bounded_capture(cmd: list[str]) -> tuple[int, str]:
        if subprocess.run is not _ORIG_SUBPROCESS_RUN:
            return _capture(cmd)
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return TIMEOUT_EXIT_CODE, f"TIMEOUT: {' '.join(cmd)} exceeded {total_timeout:.1f}s\n"
        return _capture(cmd, timeout=max(0.05, remaining))

    with deadline_context(deadline):
        for cmd in cmds:
            if isinstance(cmd, CasBuild):
                step_rc, out, _ = cas_build(list(cmd), cmd.out, run=bounded_capture)
            else:
                step_rc, out = bounded_capture(cmd)
            if out:
                chunks.append(out)
            if step_rc != 0:
                rc = step_rc
                break
    return rc, "".join(chunks), time.monotonic() - started


def _read_ready_file(path: str) -> str | None:
    """The prebuild outcome run_win_ci.py published ("ok" or "fail"), or None while it has not appeared yet."""
    if not os.path.exists(path):
        return None
    try:
        with open(path, encoding="utf-8") as f:
            content = f.read().strip()
            return content or None  # empty file means write not yet committed; retry on next poll
    except OSError:
        return None  # being replaced right now; read again on the next poll


def execute_tasks(
    ordered_tasks: list[tuple[str, str, list[list[str]]]],
    *,
    workers: int,
    boost_workers: int | None = None,
    boost_file: str = "",
    updater_ready_file: str = "",
    poll_interval: float = 0.25,
    heartbeat_secs: float | None = None,
    runner=run_cmds,
) -> tuple[dict[str, tuple[int, str, float]], bool]:
    """Run ordered_tasks with up to `workers` concurrent slots, expanding to `boost_workers` once `boost_file` appears.

    With `updater_ready_file`, updater_wire_parity_test.py is held back until that file appears: "ok" starts it next,
    anything else fails it unrun. The others start at once."""
    max_workers = max(workers, boost_workers or workers)
    can_boost = bool(boost_file) and max_workers > workers
    active_limit = workers
    boosted = False
    hb_secs = resolve_heartbeat_secs() if heartbeat_secs is None else heartbeat_secs
    started_all = time.monotonic()
    next_hb = (started_all + hb_secs) if hb_secs > 0 else None
    completed: dict[str, tuple[int, str, float]] = {}
    deferred = [t for t in ordered_tasks if updater_ready_file and os.path.basename(t[1]) == UPDATER_TEST]
    pending = deque(t for t in ordered_tasks if t not in deferred)
    in_flight: dict[concurrent.futures.Future, str] = {}
    in_flight_started: dict[concurrent.futures.Future, float] = {}

    with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as executor:
        def fill_slots() -> None:
            while len(in_flight) < active_limit and pending:
                name, _, cmds = pending.popleft()
                fut = executor.submit(runner, cmds)
                in_flight[fut] = name
                in_flight_started[fut] = time.monotonic()

        def release_deferred() -> None:
            nonlocal deferred
            status = _read_ready_file(updater_ready_file)
            if status is None:
                return
            if status == "ok":
                pending.extendleft(reversed(deferred))
            else:
                for name, _, _ in deferred:
                    completed[name] = (1, "skipped: prebuild_updater failed\n", 0.0)
            deferred = []

        if deferred:
            release_deferred()
        fill_slots()
        while in_flight or deferred:
            if in_flight:
                waits: list[float] = []
                if deferred or (can_boost and not boosted):
                    waits.append(poll_interval)
                if next_hb is not None:
                    waits.append(max(0.01, next_hb - time.monotonic()))
                timeout = min(waits) if waits else None
                done, _ = concurrent.futures.wait(
                    in_flight,
                    timeout=timeout,
                    return_when=concurrent.futures.FIRST_COMPLETED,
                )
                for fut in done:
                    name = in_flight.pop(fut)
                    in_flight_started.pop(fut, None)
                    res = fut.result()
                    completed[name] = res
                    rc, out, secs = res
                    print(f"[win-tests] done {name} (rc={rc}, {secs:.1f}s)", file=sys.stderr, flush=True)
                    if rc != 0 and out:
                        tail_lines = out.splitlines()[-FAILURE_TAIL_LINES:]
                        if tail_lines:
                            print(
                                f"[win-tests] tail {name} (rc={rc}):\n" + "\n".join(tail_lines),
                                file=sys.stderr,
                                flush=True,
                            )
            else:
                time.sleep(poll_interval)
            if deferred:
                release_deferred()
            if can_boost and not boosted and os.path.exists(boost_file):
                active_limit = max_workers
                boosted = True
            fill_slots()
            now = time.monotonic()
            if next_hb is not None and now >= next_hb:
                if in_flight:
                    running = ", ".join(
                        f"{name} ({now - in_flight_started[fut]:.0f}s)"
                        for fut, name in sorted(in_flight.items(), key=lambda item: in_flight_started[item[0]])
                    )
                    print(
                        f"[win-tests] still running ({now - started_all:.0f}s): {running}",
                        file=sys.stderr,
                        flush=True,
                    )
                elif deferred:
                    waiting_names = ", ".join(t[0] for t in deferred)
                    print(
                        f"[win-tests] waiting for prebuilt updater ({now - started_all:.0f}s): {waiting_names}",
                        file=sys.stderr,
                        flush=True,
                    )
                next_hb = now + hb_secs

    return completed, boosted


WINDOWS_CODE = re.compile(
    r"_WIN32|_WIN64|WIN32|_MSC_VER|__MINGW32__|IS_WIN|OS_WIN|(?i:windows\.h)|"
    r"HWND|HMODULE|WINAPI|dcomp|d3d11|dxgi"
)
WINDOWS_PYTHON = re.compile(
    r"win32|Win32|(?:sys\.platform|os\.name|platform\.system\(\)).*(?:Windows|['\"]nt['\"])|"
    r"ZAN_PREBUILT_UPDATER|ZAN_WIN_|run_win_ci|run_win_tests"
)
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)', re.MULTILINE)


def needs_windows(source: str) -> bool:
    """Follow local includes, including those in embedded C++ and linked companion sources."""
    test = Path(source)
    pending = [test, *map(Path, EXTRA_CC_SRCS.get(test.name, []))]
    seen = set()
    while pending:
        path = pending.pop().resolve()
        if path in seen:
            continue
        seen.add(path)
        text = path.read_text(encoding="utf-8")
        if WINDOWS_CODE.search(text):
            return True
        if path.suffix == ".py" and (path.name.startswith("win_") or WINDOWS_PYTHON.search(text)):
            return True
        for name in INCLUDE.findall(text):
            for base in (path.parent, Path("engine/overlay"), Path("ui/scripts"), Path(".")):
                candidate = base / name
                if candidate.is_file():
                    pending.append(candidate)
                    break
    return False


# Pure-Python/POSIX-gated suites fully covered by Linux native-ui-offline whose synthetic
# fixtures contain Win32 literals (e.g. "#include <windows.h>") that match needs_windows().
LINUX_COVERED_TESTS = frozenset({
    "check_pr_budget_test.py",  # cases 1-11 test check_win_sdk_headers.py text/git logic; case 12 is POSIX-only
})


def discover_tests(*, windows_only: bool = False) -> tuple[list[str], list[str]]:
    cc_tests = sorted(glob.glob(os.path.join("ui", "scripts", "*_test.cc")))
    py_tests = sorted(glob.glob(os.path.join("ui", "scripts", "*_test.py")))
    if windows_only:
        cc_tests = [src for src in cc_tests if needs_windows(src)]
        py_tests = [
            src for src in py_tests
            if os.path.basename(src) not in LINUX_COVERED_TESTS and needs_windows(src)
        ]
        if not cc_tests or UPDATER_TEST not in map(os.path.basename, py_tests):
            raise RuntimeError("Windows test discovery lost C++ tests or updater parity")
    return cc_tests, py_tests


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows-only", action="store_true", help="Linux runs the full offline suite alongside this job")
    args = parser.parse_args()
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")
    # Every compile below, in this process and in the *_test.py harnesses it starts, counts its CAS outcome here.
    with tempfile.TemporaryDirectory(prefix="zan_cpp_cas_stats_") as stats:
        os.environ[CAS_STATS_ENV] = stats
        os.environ.setdefault(PCH_DIR_ENV, os.path.join(stats, "pch"))
        return _main(stats, args.windows_only)


def _main(stats: str, windows_only: bool = False) -> int:
    started = time.monotonic()
    try:
        workers = resolve_workers()
        boost_workers = resolve_boost_workers(os.environ, workers)
        subtest_timeout = resolve_subtest_timeout()
        heartbeat_secs = resolve_heartbeat_secs()
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr, flush=True)
        return 2
    boost_file = os.environ.get("ZAN_WIN_TEST_BOOST_FILE", "").strip()
    updater_ready_file = os.environ.get("ZAN_PREBUILT_UPDATER_READY_FILE", "").strip()
    cxx = os.environ["CXX"]
    os.makedirs(os.path.join("ui", "out"), exist_ok=True)
    base_cxx = [cxx, *linker_flags(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Iengine/overlay"]
    cc_tests, py_tests = discover_tests(windows_only=windows_only)

    tasks: list[tuple[str, str, list[list[str]]]] = []
    for src in cc_tests:
        base = os.path.basename(src)
        name = base[:-3]
        exe = os.path.join("ui", "out", f"{name}.exe")
        srcs = [*EXTRA_CC_SRCS.get(base, []), src]
        tasks.append((name, src, [CasBuild([*base_cxx, *srcs, "-o", exe], exe), [exe]]))
    for script in py_tests:
        tasks.append((script.replace("\\", "/"), script, [[sys.executable, script]]))

    # Started longest first as far as that can be told (RUN_FIRST, then the largest source: the long harnesses are the
    # big files), since one left for last runs on alone after the others are done; reported in the order discovered.
    def start_order(task: tuple[str, str, list[list[str]]]) -> tuple[int, int]:
        base = os.path.basename(task[1])
        return (RUN_FIRST.index(base) if base in RUN_FIRST else len(RUN_FIRST)), -os.path.getsize(task[1])

    completed, boosted = execute_tasks(
        sorted(tasks, key=start_order),
        workers=workers,
        boost_workers=boost_workers,
        boost_file=boost_file,
        updater_ready_file=updater_ready_file,
        heartbeat_secs=heartbeat_secs,
        runner=lambda cmds: run_cmds(cmds, timeout=subtest_timeout),
    )
    results = [(name, completed[name]) for name, _, _ in tasks]

    failed = []
    for name, (rc, output, seconds) in results:
        print(f"=== {name} (rc={rc}, {seconds:.1f}s) ===", flush=True)
        if output:
            print(output, end="", flush=True)
        if rc != 0:
            failed.append(name)

    slowest = ", ".join(
        f"{name} {seconds:.1f}s" for name, (_, _, seconds) in sorted(results, key=lambda r: -r[1][2])[:5]
    )
    way = f"{workers}->{boost_workers}" if boosted else str(workers)
    cas = cas_summary(stats)
    cas_dir = os.environ.get(CAS_DIR_ENV)
    if cas_dir and not failed and os.environ.get(CAS_PRUNE_ENV) == "1":
        removed_m, removed_b, kept = cas_prune_unused(cas_dir, stats)
        cas += f" pruned={removed_m}/{removed_b} kept={kept / 1048576:.1f}MB"
    timing = f"{way}-way parallel on {os.cpu_count()} CPUs, {time.monotonic() - started:.1f}s; {cas}; slowest: {slowest}"
    if failed:
        print(f"WIN_OFFLINE_TESTS_FAILED: {len(failed)}/{len(results)} failed: {', '.join(failed)} ({timing})", flush=True)
        return 1
    print(f"WIN_OFFLINE_TESTS_OK: {len(results)}/{len(results)} passed (auto-discovered, {timing})", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
