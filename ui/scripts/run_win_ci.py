#!/usr/bin/env python3
"""Run Windows native UI Pion/embed lane and offline C++/Python test lane concurrently."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
import concurrent.futures
import os
import subprocess
import sys
import tempfile
import time

DEFAULT_CDB_PATH = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
DUMPBIN_TOKENS = ("entry point", "subsystem", "characteristics")


def _configure_utf8_streams() -> None:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def _normalize_exit_code(rc: int) -> int:
    if rc == 0:
        return 0
    if 1 <= rc <= 255:
        return rc
    return 1


def _clean_env(base_env: Mapping[str, str], *, set_vars: Mapping[str, str] | None = None,
               unset_vars: Sequence[str] = ()) -> dict[str, str]:
    env = dict(base_env)
    for key in unset_vars:
        env.pop(key, None)
    if set_vars:
        env.update(set_vars)
    return env


def _run_step(cmd: Sequence[str], *, env: Mapping[str, str], cwd: str | None = None) -> tuple[int, str]:
    proc = subprocess.run(
        list(cmd),
        cwd=cwd,
        env=dict(env),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        encoding="utf-8",
        errors="replace",
    )
    return proc.returncode, proc.stdout or ""


def _filter_dumpbin_headers(text: str) -> str:
    return "".join(
        line for line in text.splitlines(keepends=True)
        if any(tok in line.lower() for tok in DUMPBIN_TOKENS)
    )


def run_lane_a(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
) -> tuple[int, str, float]:
    """Serial Pion test/build + trace + Win32 embed smoke lane (single PION_CACHE_DIR writer)."""
    started = time.monotonic()
    chunks: list[str] = []
    pionc = base_env["PIONC"]
    cc = base_env["CC"]
    dumpbin = base_env.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    cdb_path = base_env.get("ZAN_WIN_CDB_PATH") or DEFAULT_CDB_PATH
    browser_changed = base_env.get("ZAN_BROWSER_CHANGED", "").strip().lower() == "true"

    work_root = cwd or os.getcwd()
    out_dir = os.path.join(work_root, "ui", "out")
    os.makedirs(out_dir, exist_ok=True)
    dll_rel = os.path.join("ui", "out", "zan_invar_shell.dll")
    dll_abs = os.path.join(work_root, dll_rel)
    smoke_rel = os.path.join("ui", "out", "win_embed_smoke.exe")
    corners_rel = os.path.join("ui", "out", "corners")

    clean_env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )

    # 1. shell_ui Pion tests
    rc, out = _run_step([pionc, "test", "ui/packages/shell_ui"], env=clean_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 2. zan_shell Pion tests (with runtime inventory capture when browser cases are due)
    inventory = base_env.get("INVENTORY", "")
    zan_shell_env = clean_env
    if browser_changed:
        if not inventory:
            runner_temp = base_env.get("RUNNER_TEMP", "")
            run_id = base_env.get("GITHUB_RUN_ID", "")
            run_attempt = base_env.get("GITHUB_RUN_ATTEMPT", "")
            if not (runner_temp and run_id and run_attempt):
                chunks.append("ERROR: INVENTORY (or RUNNER_TEMP/GITHUB_RUN_ID/GITHUB_RUN_ATTEMPT) is required when ZAN_BROWSER_CHANGED=true\n")
                return 1, "".join(chunks), time.monotonic() - started
            inventory = os.path.join(runner_temp, f"zan-inventory-{run_id}-{run_attempt}.tsv")
        if os.path.exists(inventory):
            chunks.append(f"ERROR: runtime inventory path already exists: {inventory}\n")
            return 1, "".join(chunks), time.monotonic() - started
        zan_shell_env = _clean_env(clean_env, set_vars={"ZAN_RUNTIME_INVENTORY_OUT": inventory})

    rc, out = _run_step([pionc, "test", "ui/packages/zan_shell"], env=zan_shell_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 3. Build zan_invar_shell.dll and report size
    rc, out = _run_step(
        [pionc, "build", "--no-main", "--emit-cdylib", dll_rel, "ui/packages/zan_shell"],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started
    if os.path.isfile(dll_abs):
        chunks.append(f"{dll_rel}: {os.path.getsize(dll_abs)} bytes\n")

    # 4. Build trace DLL when browser cases are due
    if browser_changed:
        rc, out = _run_step(
            [python_exe, "-B", "ui/scripts/real_browser/build_trace.py", "--inventory", inventory],
            env=clean_env,
            cwd=cwd,
        )
        chunks.append(out)
        if rc != 0:
            return rc, "".join(chunks), time.monotonic() - started

    # 5. Compile win_embed_smoke.exe with exact original flags
    rc, out = _run_step(
        [
            cc,
            "-O2",
            "-Iengine/overlay/chrome/browser/ui/zan",
            "ui/scripts/win_embed_smoke.c",
            "-lgdi32",
            "-luser32",
            "-lole32",
            "-loleaut32",
            "-luuid",
            "-Wl,/STACK:16777216",
            "-o",
            smoke_rel,
        ],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 6. Inspect DLL headers
    rc, out = _run_step([dumpbin, "/headers", dll_rel], env=clean_env, cwd=cwd)
    filtered = _filter_dumpbin_headers(out)
    if filtered:
        chunks.append(filtered)
    if rc != 0:
        if not filtered and out:
            chunks.append(out)
        return rc, "".join(chunks), time.monotonic() - started

    # 7. Run all 3 rounds of win_embed_smoke.exe in original order
    smoke_exec = os.path.join(work_root, smoke_rel)
    env_r1 = _clean_env(clean_env, set_vars={"INVAR_NO_DCOMP": "1"}, unset_vars=("INVAR_ALLOW_OPAQUE_CLEAR",))
    rc, out = _run_step([smoke_exec, dll_rel, "--expect-clear-fail"], env=env_r1, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    env_r2 = _clean_env(clean_env, unset_vars=("INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"))
    rc, out = _run_step([smoke_exec, dll_rel, "--sidebar-corners", corners_rel], env=env_r2, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    env_r3 = _clean_env(clean_env, set_vars={"INVAR_ALLOW_OPAQUE_CLEAR": "1"}, unset_vars=("INVAR_NO_DCOMP",))
    rc, out = _run_step([smoke_exec, dll_rel], env=env_r3, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        chunks.append(f"win_embed_smoke failed with RC={rc}\n")
        if os.path.isfile(cdb_path):
            _, cdb_out = _run_step(
                [cdb_path, "-g", "-c", "r; .exr -1; kp; q", smoke_exec, dll_rel],
                env=env_r3,
                cwd=cwd,
            )
            if cdb_out:
                chunks.append(cdb_out)
        return rc, "".join(chunks), time.monotonic() - started

    return 0, "".join(chunks), time.monotonic() - started


def run_lane_b(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    boost_file: str = "",
    updater_bin: str = "",
) -> tuple[int, str, float]:
    """Offline Windows C++20 and Python test harness lane."""
    started = time.monotonic()
    set_vars = {
        "ZAN_WIN_TEST_WORKERS": base_env.get("ZAN_WIN_TEST_WORKERS") or "3",
        "PYTHONUTF8": "1",
    }
    if updater_bin:
        set_vars["ZAN_PREBUILT_UPDATER_BIN"] = updater_bin
    if boost_file:
        set_vars["ZAN_WIN_TEST_BOOST_FILE"] = boost_file
        set_vars["ZAN_WIN_TEST_BOOST_WORKERS"] = base_env.get("ZAN_WIN_TEST_BOOST_WORKERS") or "4"
    lane_b_env = _clean_env(
        base_env,
        set_vars=set_vars,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    script = base_env.get("ZAN_WIN_TESTS_SCRIPT") or "ui/scripts/run_win_tests.py"
    rc, out = _run_step([python_exe, script], env=lane_b_env, cwd=cwd)
    return rc, out, time.monotonic() - started


def prebuild_updater(
    base_env: Mapping[str, str],
    out_dir: str,
    *,
    cwd: str | None = None,
) -> tuple[int, str, float, str]:
    """Build zan-updater once before the lanes run, so Lane A stays the only PION_CACHE_DIR writer while they
    overlap and updater_wire_parity_test.py (Lane B) runs the binary instead of building it beside Lane A."""
    started = time.monotonic()
    pionc = base_env.get("PIONC")
    if not pionc:
        return 0, "", 0.0, ""
    updater_bin = os.path.join(out_dir, "zan-updater.exe" if os.name == "nt" else "zan-updater")
    env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    rc, out = _run_step([pionc, "build", "--locked", "updater/pion/updater", "-o", updater_bin], env=env, cwd=cwd)
    return rc, out, time.monotonic() - started, updater_bin


def run_win_ci(
    base_env: Mapping[str, str] | None = None,
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
) -> int:
    _configure_utf8_streams()
    env = dict(os.environ if base_env is None else base_env)
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="zan_win_ci_boost_") as boost_dir:
        boost_file = os.path.join(boost_dir, "lane_a_done")
        rc_u, out_u, secs_u, updater_bin = prebuild_updater(env, boost_dir, cwd=cwd)
        if updater_bin:
            print(f"=== Prebuild zan-updater (rc={rc_u}, {secs_u:.1f}s) ===", flush=True)
            if out_u:
                print(out_u, end="" if out_u.endswith("\n") else "\n", flush=True)
        if rc_u != 0:
            print(f"WIN_CI_LANES: prebuild updater {secs_u:.1f}s (rc={rc_u}); lanes not started", flush=True)
            return _normalize_exit_code(rc_u)

        def run_lane_a_and_signal() -> tuple[int, str, float]:
            try:
                return run_lane_a(env, cwd=cwd, python_exe=python_exe)
            finally:
                try:
                    with open(boost_file, "wb"):
                        pass
                except OSError:
                    pass

        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            fut_a = pool.submit(run_lane_a_and_signal)
            fut_b = pool.submit(
                run_lane_b, env, cwd=cwd, python_exe=python_exe, boost_file=boost_file, updater_bin=updater_bin,
            )
            rc_a, out_a, secs_a = fut_a.result()
            rc_b, out_b, secs_b = fut_b.result()
    total = time.monotonic() - started

    print(f"=== Lane A: Pion tests, zan_invar_shell.dll & Win32 embed smoke (rc={rc_a}, {secs_a:.1f}s) ===", flush=True)
    if out_a:
        print(out_a, end="" if out_a.endswith("\n") else "\n", flush=True)
    print(f"=== Lane B: Offline C++20 & Python tests (rc={rc_b}, {secs_b:.1f}s) ===", flush=True)
    if out_b:
        print(out_b, end="" if out_b.endswith("\n") else "\n", flush=True)
    print(
        f"WIN_CI_LANES: prebuild updater {secs_u:.1f}s, Lane A {secs_a:.1f}s (rc={rc_a}), "
        f"Lane B {secs_b:.1f}s (rc={rc_b}), total {total:.1f}s",
        flush=True,
    )
    if rc_a != 0:
        return _normalize_exit_code(rc_a)
    if rc_b != 0:
        return _normalize_exit_code(rc_b)
    return 0


def main() -> int:
    _configure_utf8_streams()
    return run_win_ci()


if __name__ == "__main__":
    raise SystemExit(main())
