#!/usr/bin/env python3
"""Run Windows native UI Pion/embed lane and offline C++/Python test lane concurrently."""

from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
import argparse
import concurrent.futures
import contextlib
import math
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import traceback

from cpp_host_harness import CAS_DIR_ENV, cancel_context as _cas_cancel_context, cas_build
import win_subprocess

DEFAULT_CDB_PATH = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
DUMPBIN_TOKENS = ("entry point", "subsystem", "characteristics")
TIMEOUT_EXIT_CODE = 124
CANCELLED_EXIT_CODE = 130
DEFAULT_STEP_TIMEOUT_SECS = 480.0
DEFAULT_LANE_B_TIMEOUT_SECS = 600.0
DEFAULT_HEARTBEAT_SECS = 30.0
CANCEL_DRAIN_TIMEOUT_SECS = 25.0
TIMEOUT_TAIL_CHARS = 4000
STEP_TIMEOUT_ENV = "ZAN_WIN_CI_STEP_TIMEOUT_SECS"
LANE_B_TIMEOUT_ENV = "ZAN_WIN_CI_LANE_B_TIMEOUT_SECS"
HEARTBEAT_ENV = "ZAN_WIN_CI_HEARTBEAT_SECS"
PROCESS_TREE_OWNED_ENV = "ZAN_CI_PROCESS_TREE_OWNED"
_PRINT_LOCK = threading.Lock()
_STEP_CTX = threading.local()
_UNSET = object()
# Official opt-out variables for Visual Studio / .NET / vcpkg telemetry so background uploaders
# (such as vctip.exe) are less likely to spawn; temp-file output capture below eliminates the
# PIPE EOF deadlock even if a toolchain grandchild still outlives its parent.
DEFAULT_TELEMETRY_OPTOUT_ENV = {
    "VSCMD_SKIP_SENDTELEMETRY": "1",
    "DOTNET_CLI_TELEMETRY_OPTOUT": "1",
    "VCPKG_DISABLE_METRICS": "1",
}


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
    for key, val in DEFAULT_TELEMETRY_OPTOUT_ENV.items():
        env.setdefault(key, val)
    for key in unset_vars:
        env.pop(key, None)
    if set_vars:
        env.update(set_vars)
    return env


def _log_progress(message: str) -> None:
    with _PRINT_LOCK:
        print(f"[win-ci] {message}", flush=True)


def _parse_timeout_env(env: Mapping[str, str], key: str, *, allow_zero: bool = False) -> float | None:
    raw = env.get(key)
    if raw is None or not raw.strip():
        return None
    try:
        value = float(raw.strip())
    except ValueError as exc:
        raise ValueError(f"Invalid {key}={raw!r}: expected a number") from exc
    if not math.isfinite(value) or value < 0 or (not allow_zero and value <= 0):
        kind = "non-negative" if allow_zero else "positive"
        raise ValueError(f"Invalid {key}={raw!r}: expected a {kind} finite number")
    return value


def _resolve_step_timeout(
    env: Mapping[str, str],
    *,
    is_lane_b: bool = False,
    override: float | None = None,
) -> float:
    if override is not None:
        if not math.isfinite(override) or override <= 0:
            raise ValueError(f"Invalid timeout={override!r}: expected a positive finite number")
        return override
    if is_lane_b:
        val = _parse_timeout_env(env, LANE_B_TIMEOUT_ENV)
        if val is not None:
            return val
    val = _parse_timeout_env(env, STEP_TIMEOUT_ENV)
    if val is not None:
        return val
    return DEFAULT_LANE_B_TIMEOUT_SECS if is_lane_b else DEFAULT_STEP_TIMEOUT_SECS


def _resolve_heartbeat_secs(env: Mapping[str, str], *, override: float | None = None) -> float:
    if override is not None:
        if not math.isfinite(override) or override < 0:
            raise ValueError(f"Invalid heartbeat_secs={override!r}: expected a non-negative finite number")
        return override
    val = _parse_timeout_env(env, HEARTBEAT_ENV, allow_zero=True)
    return DEFAULT_HEARTBEAT_SECS if val is None else val


@contextlib.contextmanager
def _step_context(
    name: str,
    *,
    timeout: float | None,
    heartbeat_secs: float,
    emit_progress: bool = True,
    own_process_group: bool = False,
    cancel_event: threading.Event | None = None,
):
    prev = (
        getattr(_STEP_CTX, "name", _UNSET),
        getattr(_STEP_CTX, "timeout", _UNSET),
        getattr(_STEP_CTX, "heartbeat_secs", _UNSET),
        getattr(_STEP_CTX, "emit_progress", _UNSET),
        getattr(_STEP_CTX, "own_process_group", _UNSET),
        getattr(_STEP_CTX, "cancel_event", _UNSET),
    )
    _STEP_CTX.name = name
    _STEP_CTX.timeout = timeout
    _STEP_CTX.heartbeat_secs = heartbeat_secs
    _STEP_CTX.emit_progress = emit_progress
    _STEP_CTX.own_process_group = own_process_group
    if cancel_event is not None:
        _STEP_CTX.cancel_event = cancel_event
    try:
        yield
    finally:
        for attr, old_val in zip(
            ("name", "timeout", "heartbeat_secs", "emit_progress", "own_process_group", "cancel_event"),
            prev,
        ):
            if old_val is _UNSET:
                if hasattr(_STEP_CTX, attr):
                    delattr(_STEP_CTX, attr)
            else:
                setattr(_STEP_CTX, attr, old_val)


@contextlib.contextmanager
def _cancel_context(cancel_event: threading.Event | None):
    prev = getattr(_STEP_CTX, "cancel_event", _UNSET)
    if cancel_event is not None:
        _STEP_CTX.cancel_event = cancel_event
    try:
        yield
    finally:
        if prev is _UNSET:
            if hasattr(_STEP_CTX, "cancel_event"):
                delattr(_STEP_CTX, "cancel_event")
        else:
            _STEP_CTX.cancel_event = prev


def _pgid_has_survivors(pgid: int) -> bool:
    if pgid <= 0:
        return False
    try:
        os.killpg(pgid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def _kill_process_tree(proc: subprocess.Popen[bytes]) -> tuple[bool, str]:
    """Terminate `proc` and its entire descendant process tree without using subprocess.PIPE.

    Returns `(clean, detail)` describing whether tree cleanup succeeded or encountered a warning.
    """
    already_exited = proc.poll() is not None
    if os.name == "nt":
        if already_exited:
            return True, "process already exited"
        tk_rc: int | None = None
        tk_err: str | None = None
        kill_err: str | None = None
        wait_timed_out = False
        try:
            tk = subprocess.run(
                ["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=False,
                timeout=15,
            )
            tk_rc = tk.returncode
        except (OSError, subprocess.SubprocessError) as exc:
            tk_err = str(exc)
        if proc.poll() is None:
            try:
                proc.kill()
            except OSError as exc:
                kill_err = str(exc)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            wait_timed_out = True
        still_alive = proc.poll() is None
        if tk_err is not None:
            _log_progress(f"WARNING: taskkill /T /F /PID {proc.pid} failed: {tk_err}")
            return False, f"taskkill failed ({tk_err}); fallback kill applied"
        if tk_rc not in (None, 0):
            _log_progress(f"WARNING: taskkill /T /F /PID {proc.pid} exited rc={tk_rc}")
            return False, f"taskkill exited rc={tk_rc}; fallback kill applied"
        if wait_timed_out or kill_err is not None or still_alive:
            reasons: list[str] = []
            if wait_timed_out:
                reasons.append("proc.wait timed out")
            if kill_err is not None:
                reasons.append(f"fallback kill failed ({kill_err})")
            if still_alive:
                reasons.append("process still alive")
            detail = "; ".join(reasons)
            _log_progress(f"WARNING: process {proc.pid} exit unconfirmed after taskkill: {detail}")
            return False, f"process exit unconfirmed after taskkill ({detail})"
        return True, "process tree terminated"

    # POSIX: child was spawned with start_new_session=True, so pgid == proc.pid owns only its tree.
    # Even if the leader already exited, descendants ignoring SIGTERM can still be alive in pgid.
    pgid = proc.pid
    if pgid > 0:
        try:
            os.killpg(pgid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        except PermissionError:
            if not already_exited:
                try:
                    proc.terminate()
                except OSError:
                    pass
        if proc.poll() is None:
            try:
                proc.wait(timeout=0.3)
            except subprocess.TimeoutExpired:
                pass
        if _pgid_has_survivors(pgid):
            try:
                os.killpg(pgid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            except PermissionError:
                if proc.poll() is None:
                    try:
                        proc.kill()
                    except OSError:
                        pass
            deadline = time.monotonic() + 1.0
            while time.monotonic() < deadline and _pgid_has_survivors(pgid):
                time.sleep(0.02)
    if proc.poll() is None:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass
    if proc.poll() is None or _pgid_has_survivors(pgid):
        _log_progress(f"WARNING: process group {pgid} still has surviving members after SIGKILL")
        return False, "process tree cleanup incomplete (survivors may remain)"
    return True, "process tree terminated"


def _tail_output(text: str, max_chars: int = TIMEOUT_TAIL_CHARS) -> str:
    if len(text) <= max_chars:
        return text
    return f"... (truncated {len(text) - max_chars} chars) ...\n" + text[-max_chars:]


def _run_step(cmd: Sequence[str], *, env: Mapping[str, str], cwd: str | None = None) -> tuple[int, str]:
    """Run `cmd` with temp-file capture (never PIPE), bounded timeout, process-tree cleanup, and heartbeats."""
    cmd_list = list(cmd)
    ctx_name = getattr(_STEP_CTX, "name", _UNSET)
    label = (os.path.basename(cmd_list[0]) if cmd_list else "step") if ctx_name is _UNSET else str(ctx_name)
    ctx_emit = getattr(_STEP_CTX, "emit_progress", _UNSET)
    emit_progress = False if ctx_emit is _UNSET else bool(ctx_emit)
    ctx_timeout = getattr(_STEP_CTX, "timeout", _UNSET)
    timeout = _parse_timeout_env(env, STEP_TIMEOUT_ENV) if ctx_timeout is _UNSET else ctx_timeout
    ctx_hb = getattr(_STEP_CTX, "heartbeat_secs", _UNSET)
    if ctx_hb is _UNSET:
        hb_env = _parse_timeout_env(env, HEARTBEAT_ENV, allow_zero=True)
        heartbeat_secs = (hb_env if hb_env is not None else (DEFAULT_HEARTBEAT_SECS if emit_progress else 0.0))
    else:
        heartbeat_secs = float(ctx_hb)
    cancel_event: threading.Event | None = getattr(_STEP_CTX, "cancel_event", None)
    if cancel_event is not None and cancel_event.is_set():
        return CANCELLED_EXIT_CODE, f"CANCELLED: step '{label}' skipped before start.\n"

    if emit_progress:
        _log_progress(f"START {label}")

    started = time.monotonic()
    tmp_dir = tempfile.mkdtemp(prefix="zan_win_ci_out_")
    out_path = os.path.join(tmp_dir, "out.log")
    own_process_group = bool(getattr(_STEP_CTX, "own_process_group", False))
    own_exit_pgroup = (os.name != "nt") and own_process_group and callable(getattr(os, "waitid", None))
    child_env = dict(env)
    popen_kwargs: dict[str, object] = {}
    if os.name == "nt":
        popen_kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        popen_kwargs["start_new_session"] = True
        if own_exit_pgroup:
            child_env[PROCESS_TREE_OWNED_ENV] = "1"

    timed_out = False
    cancelled = False
    kill_detail = "process tree terminated"
    rc = 1
    pid = -1
    try:
        with open(out_path, "wb") as out_file:
            proc = subprocess.Popen(
                cmd_list,
                cwd=cwd,
                env=child_env,
                stdout=out_file,
                stderr=subprocess.STDOUT,
                **popen_kwargs,
            )
            pid = proc.pid
            deadline = (started + timeout) if timeout is not None else None
            next_hb = (started + heartbeat_secs) if heartbeat_secs > 0 else None
            use_waitid = own_exit_pgroup and isinstance(proc, subprocess.Popen) and proc.pid > 0
            try:
                while True:
                    if cancel_event is not None and cancel_event.is_set():
                        cancelled = True
                        break
                    now = time.monotonic()
                    if deadline is not None and now >= deadline:
                        timed_out = True
                        break
                    if next_hb is not None and now >= next_hb:
                        _log_progress(f"still running {label} ({now - started:.1f}s)")
                        next_hb = now + heartbeat_secs
                    waits: list[float] = []
                    if deadline is not None:
                        waits.append(max(0.01, deadline - now))
                    if next_hb is not None:
                        waits.append(max(0.01, next_hb - now))
                    if cancel_event is not None:
                        waits.append(0.05)
                    wait_slice = min(waits) if waits else None
                    if use_waitid:
                        try:
                            info = os.waitid(os.P_PID, proc.pid, os.WEXITED | os.WNOWAIT | os.WNOHANG)
                        except ChildProcessError:
                            polled = proc.poll()
                            if polled is not None:
                                rc = polled
                                break
                            info = None
                        if info is not None:
                            try:
                                os.killpg(proc.pid, signal.SIGKILL)
                            except (ProcessLookupError, PermissionError):
                                pass
                            rc = proc.wait()
                            break
                        time.sleep(min(0.02, wait_slice) if wait_slice is not None else 0.02)
                        continue
                    try:
                        rc = proc.wait(timeout=wait_slice)
                        break
                    except subprocess.TimeoutExpired:
                        continue
            except BaseException:
                _kill_process_tree(proc)
                raise
            if timed_out or cancelled:
                _, kill_detail = _kill_process_tree(proc)
        out_end = os.path.getsize(out_path)
        captured = win_subprocess._decode_universal_newlines(
            win_subprocess._read_bounded_bytes(out_path, out_end)
        )
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)
        if os.path.exists(tmp_dir):
            with win_subprocess._PENDING_CLEANUP_LOCK:
                win_subprocess._PENDING_CLEANUP_DIRS.add(tmp_dir)

    elapsed = time.monotonic() - started
    if cancelled:
        _log_progress(f"CANCELLED {label} after {elapsed:.1f}s (pid={pid})")
        return CANCELLED_EXIT_CODE, f"CANCELLED: step '{label}' interrupted after {elapsed:.1f}s (pid={pid}); {kill_detail}.\n"
    if timed_out:
        _log_progress(f"TIMEOUT {label} after {elapsed:.1f}s (limit={timeout:.1f}s, pid={pid})")
        tail = _tail_output(captured)
        msg = (
            f"TIMEOUT: step '{label}' exceeded {timeout:.1f}s limit "
            f"(elapsed {elapsed:.1f}s, pid={pid}); {kill_detail}.\n"
        )
        if tail:
            msg += f"--- captured output tail ({label}) ---\n{tail}"
            if not msg.endswith("\n"):
                msg += "\n"
        else:
            msg += f"--- captured output tail ({label}): (empty) ---\n"
        return TIMEOUT_EXIT_CODE, msg

    if emit_progress:
        _log_progress(f"DONE {label} (rc={rc}, {elapsed:.1f}s)")
    return rc, captured


def _filter_dumpbin_headers(text: str) -> str:
    return "".join(
        line for line in text.splitlines(keepends=True)
        if any(tok in line.lower() for tok in DUMPBIN_TOKENS)
    )


def _timed_step(timings: list[str], label: str, cmd: Sequence[str], *, env: Mapping[str, str],
                cwd: str | None = None) -> tuple[int, str]:
    started = time.monotonic()
    timeout = _resolve_step_timeout(env)
    heartbeat_secs = _resolve_heartbeat_secs(env)
    try:
        with _step_context(f"lane_a:{label}", timeout=timeout, heartbeat_secs=heartbeat_secs, own_process_group=True):
            return _run_step(cmd, env=env, cwd=cwd)
    finally:
        timings.append(f"{label} {time.monotonic() - started:.1f}s")


def run_lane_a(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    on_pion_done: Callable[[], None] | None = None,
) -> tuple[int, str, float]:
    """Serial Pion steps (single PION_CACHE_DIR writer), then GPU builds and WARP E2E, ending with one
    LANE_A_STEPS line that says how long each step it ran took. Invokes `on_pion_done` once all Pion steps finish
    so `prebuild_updater` can overlap with the non-Pion GPU build and WARP test tail."""
    timings: list[str] = []
    rc, out, secs = _run_lane_a(base_env, timings, cwd=cwd, python_exe=python_exe, on_pion_done=on_pion_done)
    if timings:
        out += ("" if not out or out.endswith("\n") else "\n") + "LANE_A_STEPS: " + ", ".join(timings) + "\n"
    return rc, out, secs


def _run_lane_a(
    base_env: Mapping[str, str],
    timings: list[str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    on_pion_done: Callable[[], None] | None = None,
) -> tuple[int, str, float]:
    started = time.monotonic()
    chunks: list[str] = []
    pionc = base_env["PIONC"]
    cc = base_env["CC"]
    dumpbin = base_env.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    browser_changed = base_env.get("ZAN_BROWSER_CHANGED", "").strip().lower() == "true"

    work_root = cwd or os.getcwd()
    out_dir = os.path.join(work_root, "ui", "out")
    os.makedirs(out_dir, exist_ok=True)

    clean_env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )

    # 1. shell_ui Pion tests
    shell_ui_cmd = [pionc, "test", "ui/packages/shell_ui"]
    if base_env.get("ZAN_REACH_DIR"):
        shell_ui_cmd = [python_exe, "ui/scripts/pion_reach_cache.py", pionc, "shell_ui"]
    rc, out = _timed_step(timings, "shell_ui", shell_ui_cmd, env=clean_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 2. zan_shell Pion tests (with PION_CAS_TRACE=1 to stderr, plus runtime inventory when browser cases are due)
    inventory = base_env.get("INVENTORY", "")
    zan_shell_set = {"PION_CAS_TRACE": "1"}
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
        zan_shell_set["ZAN_RUNTIME_INVENTORY_OUT"] = inventory
    zan_shell_env = _clean_env(clean_env, set_vars=zan_shell_set)

    zan_shell_cmd = [pionc, "test", "ui/packages/zan_shell"]
    if base_env.get("ZAN_REACH_DIR"):
        zan_shell_cmd = [python_exe, "ui/scripts/pion_reach_cache.py", pionc, "zan_shell"]
    rc, out = _timed_step(timings, "zan_shell", zan_shell_cmd, env=zan_shell_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 3. Build Windows windowless remote UI producer DLL (writes PION_CACHE_DIR; must finish before build_trace & on_pion_done)
    remote_dll_rel = os.path.join("ui", "out", "zan_remote.dll")
    remote_dll_abs = os.path.join(work_root, remote_dll_rel)
    rc, out = _timed_step(
        timings, "remote_dll",
        [python_exe, "-B", "ui/scripts/build-win-remote.py", "--out", remote_dll_rel],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started
    if os.path.isfile(remote_dll_abs):
        chunks.append(f"{remote_dll_rel}: {os.path.getsize(remote_dll_abs)} bytes\n")

    # 3b. Build trace DLL when browser cases are due (after zan_remote.dll exists)
    if browser_changed:
        rc, out = _timed_step(
            timings, "build_trace",
            [python_exe, "-B", "ui/scripts/real_browser/build_trace.py", "--inventory", inventory],
            env=clean_env,
            cwd=cwd,
        )
        chunks.append(out)
        if rc != 0:
            return rc, "".join(chunks), time.monotonic() - started

    # 3c. Resolve pion-native gpu/native once via `pionc fetch --locked --json` before releasing PION_CACHE_DIR.
    rc, out = _timed_step(
        timings, "gpu_native_fetch",
        [python_exe, "-B", "ui/scripts/build-win-gpu.py", "--resolve-gpu-native-dir"],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started
    gpu_native_dir = next((ln.strip() for ln in reversed(out.splitlines()) if ln.strip()), "")
    if not gpu_native_dir:
        chunks.append("gpu_native_fetch returned empty path\n")
        return 1, "".join(chunks), time.monotonic() - started

    # All PION_CACHE_DIR writers in Lane A are now done; release prebuild_updater to overlap with GPU builds.
    if on_pion_done is not None:
        on_pion_done()

    # 4. Inspect remote DLL headers
    rc, out = _timed_step(timings, "dumpbin", [dumpbin, "/headers", remote_dll_rel], env=clean_env, cwd=cwd)
    filtered = _filter_dumpbin_headers(out)
    if filtered:
        chunks.append(filtered)
    if rc != 0:
        if not filtered and out:
            chunks.append(out)
        return rc, "".join(chunks), time.monotonic() - started

    gpu_dll_rel = os.path.join("ui", "out", "zan_invar_gpu.dll")
    gpu_test_dll_rel = os.path.join("ui", "out", "zan_invar_gpu_test.dll")
    remote_test_rel = os.path.join("ui", "out", "remote_win_gpu_test.exe")

    def build_gpu(chunks: list[str], timings: list[str]) -> int:
        rc, out = _timed_step(
            timings, "gpu_dlls",
            [
                python_exe, "-B", "ui/scripts/build-win-gpu.py",
                "--gpu-native-dir", gpu_native_dir,
                "--prod-out", gpu_dll_rel,
                "--test-out", gpu_test_dll_rel,
            ],
            env=clean_env,
            cwd=cwd,
        )
        chunks.append(out)
        if rc != 0:
            return rc

        iv_wire_obj_rel = os.path.join("ui", "out", "remote_win_gpu_iv_wire.o")
        iv_wire_cmd = [
            cc,
            "-O2",
            "-c",
            "-Iui/deps/invar/packages/host/wire",
            "ui/deps/invar/packages/host/wire/iv_wire.c",
            "-o",
            iv_wire_obj_rel,
        ]
        rc, out = _timed_step(timings, "iv_wire.c", iv_wire_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        remote_ops_obj_rel = os.path.join("ui", "out", "remote_win_gpu_remote_ops.o")
        remote_ops_cmd = [
            cc,
            "-O2",
            "-c",
            "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote",
            "-Iui/deps/invar/packages/host_remote/native",
            "ui/deps/invar/packages/host_remote/native/remote_ops.c",
            "-o",
            remote_ops_obj_rel,
        ]
        rc, out = _timed_step(timings, "remote_ops.c", remote_ops_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        # Split compile (-c) from link so cpp_host_harness.cas_build caches the TU instead of bypassing on .o inputs.
        cxx = base_env.get("CXX") or cc
        remote_test_obj_rel = os.path.join("ui", "out", "remote_win_gpu_test.o")
        remote_test_obj_abs = os.path.join(work_root, remote_test_obj_rel)
        remote_test_compile_cmd = [
            cxx,
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Iengine/overlay/gpu/ipc/service/zan",
            "-Iengine/overlay/chrome/browser/ui/zan",
            "-Iui/native",
            "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote",
            "-Iui/deps/invar/packages/host_remote/native",
            "-c",
            "ui/scripts/remote_win_gpu_test.cpp",
            "-o",
            remote_test_obj_abs,
        ]
        if base_env.get(CAS_DIR_ENV) and os.environ.get(CAS_DIR_ENV) == base_env.get(CAS_DIR_ENV):
            rt_started = time.monotonic()
            with (
                _step_context(
                    "lane_a:remote_win_gpu_test.cpp",
                    timeout=_resolve_step_timeout(clean_env),
                    heartbeat_secs=_resolve_heartbeat_secs(clean_env),
                    own_process_group=True,
                ),
                _cas_cancel_context(getattr(_STEP_CTX, "cancel_event", None)),
            ):
                rc, out, kind = cas_build(
                    remote_test_compile_cmd,
                    remote_test_obj_abs,
                    work=cwd,
                    run=lambda cmd: _run_step(cmd, env=clean_env, cwd=cwd),
                )
            chunks.append(f"remote_win_gpu_test.cpp cas={kind}\n")
            timings.append(f"remote_win_gpu_test.cpp {time.monotonic() - rt_started:.1f}s")
        else:
            rc, out = _timed_step(timings, "remote_win_gpu_test.cpp", remote_test_compile_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        remote_test_link_cmd = [
            cxx,
            remote_test_obj_rel,
            iv_wire_obj_rel,
            remote_ops_obj_rel,
            "-ld3d11",
            "-ldxgi",
            "-lole32",
            "-o",
            remote_test_rel,
        ]
        rc, out = _timed_step(timings, "remote_win_gpu_test.link", remote_test_link_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        return rc

    # Each side owns its output until both finish. Keep partial logs on launch errors.
    def capture(step: Callable[[list[str], list[str]], int]) -> tuple[int, str, list[str], float]:
        output: list[str] = []
        steps: list[str] = []
        begin = time.monotonic()
        try:
            code = step(output, steps)
        except Exception:
            output.append(traceback.format_exc())
            code = 1
        return code, "".join(output), steps, time.monotonic() - begin

    gpu_rc, gpu_out, gpu_steps, gpu_secs = capture(build_gpu)
    chunks.append(gpu_out)
    timings.extend(gpu_steps)
    timings.append(f"gpu_build {gpu_secs:.1f}s")
    if gpu_rc:
        chunks.append(f"\ngpu_build rc={gpu_rc}\n")
        return gpu_rc, "".join(chunks), time.monotonic() - started

    # Cross-DLL WARP E2E + IV_DEVICE_LOST + COM refcount gate.
    remote_test_exec = os.path.join(work_root, remote_test_rel)
    try:
        rc, out = _timed_step(
            timings, "remote_win_gpu_test",
            [remote_test_exec, remote_dll_rel, gpu_dll_rel, gpu_test_dll_rel],
            env=clean_env,
            cwd=cwd,
        )
    except OSError:
        rc, out = 1, traceback.format_exc()
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    return 0, "".join(chunks), time.monotonic() - started


def run_lane_b(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    boost_file: str = "",
    updater_bin: str = "",
    updater_ready_file: str = "",
    timeout: float | None = None,
    heartbeat_secs: float | None = None,
) -> tuple[int, str, float]:
    """Offline Windows C++20 and Python test harness lane."""
    started = time.monotonic()
    set_vars = {
        "ZAN_WIN_TEST_WORKERS": base_env.get("ZAN_WIN_TEST_WORKERS") or "2",
        "PYTHONUTF8": "1",
        "PYTHONUNBUFFERED": "1",
    }
    if updater_bin:
        set_vars["ZAN_PREBUILT_UPDATER_BIN"] = updater_bin
    if updater_ready_file:
        set_vars["ZAN_PREBUILT_UPDATER_READY_FILE"] = updater_ready_file
    if boost_file:
        set_vars["ZAN_WIN_TEST_BOOST_FILE"] = boost_file
        set_vars["ZAN_WIN_TEST_BOOST_WORKERS"] = base_env.get("ZAN_WIN_TEST_BOOST_WORKERS") or "4"
    lane_b_env = _clean_env(
        base_env,
        set_vars=set_vars,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    script = base_env.get("ZAN_WIN_TESTS_SCRIPT") or "ui/scripts/run_win_tests.py"
    args = ["--windows-only"] if base_env.get("ZAN_WIN_ONLY") == "1" else []
    step_label = f"lane_b:{os.path.basename(script)}"
    step_timeout = _resolve_step_timeout(lane_b_env, is_lane_b=True, override=timeout)
    step_heartbeat = _resolve_heartbeat_secs(lane_b_env, override=heartbeat_secs)
    with _step_context(step_label, timeout=step_timeout, heartbeat_secs=step_heartbeat, own_process_group=True):
        rc, out = _run_step([python_exe, script, *args], env=lane_b_env, cwd=cwd)
    return rc, out, time.monotonic() - started


def prebuild_updater(
    base_env: Mapping[str, str],
    out_dir: str,
    *,
    cwd: str | None = None,
) -> tuple[int, str, float, str]:
    """Build zan-updater once, ahead of Lane A on the same thread, so only one pionc writes PION_CACHE_DIR at a time
    and updater_wire_parity_test.py (Lane B) runs the binary instead of building it beside Lane A."""
    started = time.monotonic()
    pionc = base_env.get("PIONC")
    if not pionc:
        return 0, "", 0.0, ""
    updater_bin = os.path.join(out_dir, "zan-updater.exe" if os.name == "nt" else "zan-updater")
    env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    with _step_context(
        "prebuild_updater",
        timeout=_resolve_step_timeout(env),
        heartbeat_secs=_resolve_heartbeat_secs(env),
        own_process_group=True,
    ):
        rc, out = _run_step([pionc, "build", "--locked", "updater/pion/updater", "-o", updater_bin], env=env, cwd=cwd)
    return rc, out, time.monotonic() - started, updater_bin


def _write_ready_file(path: str, ok: bool) -> None:
    """Atomically publish the prebuild outcome ("ok" or "fail") that Lane B waits on before updater_wire_parity_test.py."""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("ok\n" if ok else "fail\n")
    os.replace(tmp, path)


def _print_block(title: str, out: str) -> None:
    with _PRINT_LOCK:
        print(title, flush=True)
        if out:
            print(out, end="" if out.endswith("\n") else "\n", flush=True)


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
        updater_bin = ""
        updater_ready_file = ""
        if env.get("PIONC"):
            updater_bin = os.path.join(boost_dir, "zan-updater.exe" if os.name == "nt" else "zan-updater")
            updater_ready_file = os.path.join(boost_dir, "updater_ready")
        prebuild: dict[str, object] = {"state": "not_started", "rc": 0, "secs": 0.0, "out": "", "started": False}
        prebuild_fut_box: list[concurrent.futures.Future[None]] = []
        lane_a_result: tuple[int, str, float] | None = None
        lane_b_result: tuple[int, str, float] | None = None
        fut_a: concurrent.futures.Future[tuple[int, str, float]] | None = None
        fut_b: concurrent.futures.Future[tuple[int, str, float]] | None = None
        cancel_event = threading.Event()

        # Lane A runs its Pion steps (shell_ui, zan_shell, dll, optional build_trace) first, then launches
        # prebuild_updater in parallel with Lane A's non-Pion Win32 embed smoke tail (~10s). Only one pionc
        # ever writes PION_CACHE_DIR at a time, while prebuild_updater overlaps with win_embed_smoke instead of
        # blocking Lane A's start. updater_ready_file is always written so Lane B never waits forever.
        pool = concurrent.futures.ThreadPoolExecutor(max_workers=3)
        first_exc: BaseException | None = None

        def _signal_boost() -> None:
            if not os.path.exists(boost_file):
                try:
                    with open(boost_file, "wb"):
                        pass
                except OSError:
                    pass

        try:
            def _run_prebuild_job() -> None:
                rc_u = 1
                t0 = time.monotonic()
                try:
                    with _cancel_context(cancel_event):
                        rc_u, out_u, secs_u, _ = prebuild_updater(env, boost_dir, cwd=cwd)
                    prebuild.update(state="done", rc=rc_u, secs=secs_u, out=out_u)
                except BaseException:
                    prebuild.update(state="error", rc=1, secs=time.monotonic() - t0, out=traceback.format_exc())
                    raise
                finally:
                    if updater_ready_file:
                        try:
                            _write_ready_file(updater_ready_file, rc_u == 0)
                        except OSError as exc:
                            _log_progress(f"WARNING: could not write {updater_ready_file}: {exc}")

            def _start_prebuild() -> None:
                # Pion steps are done; boost Lane B (2->4) while win_embed_smoke runs its DWM/WARP tail.
                _signal_boost()
                if updater_bin and not prebuild["started"]:
                    prebuild["started"] = True
                    prebuild["state"] = "running"
                    prebuild_fut_box.append(pool.submit(_run_prebuild_job))

            def run_lane_a_then_prebuild() -> tuple[int, str, float]:
                nonlocal lane_a_result
                try:
                    with _cancel_context(cancel_event):
                        lane_a_res = run_lane_a(env, cwd=cwd, python_exe=python_exe, on_pion_done=_start_prebuild)
                    lane_a_result = lane_a_res
                    if prebuild_fut_box:
                        prebuild_fut_box[0].result()
                    elif updater_ready_file:
                        # Lane A failed before Pion steps finished; unblock Lane B's deferred updater parity test.
                        try:
                            _write_ready_file(updater_ready_file, False)
                        except OSError as exc:
                            _log_progress(f"WARNING: could not write {updater_ready_file}: {exc}")
                    return lane_a_res
                finally:
                    if updater_ready_file and not os.path.exists(updater_ready_file):
                        try:
                            _write_ready_file(updater_ready_file, False)
                        except OSError:
                            pass
                    _signal_boost()

            def run_lane_b_job() -> tuple[int, str, float]:
                with _cancel_context(cancel_event):
                    return run_lane_b(
                        env, cwd=cwd, python_exe=python_exe, boost_file=boost_file,
                        updater_bin=updater_bin, updater_ready_file=updater_ready_file,
                    )

            fut_a = pool.submit(run_lane_a_then_prebuild)
            fut_b = pool.submit(run_lane_b_job)
            for fut in concurrent.futures.as_completed((fut_a, fut_b)):
                try:
                    res = fut.result()
                except BaseException as exc:
                    if first_exc is None:
                        first_exc = exc
                    if isinstance(exc, KeyboardInterrupt):
                        raise
                else:
                    if fut is fut_a:
                        lane_a_result = res
                    else:
                        lane_b_result = res
            if first_exc is not None:
                raise first_exc
        finally:
            interrupted = sys.exc_info()[0] is not None
            if interrupted:
                cancel_event.set()
                if updater_ready_file and not os.path.exists(updater_ready_file):
                    try:
                        _write_ready_file(updater_ready_file, False)
                    except OSError:
                        pass
                _signal_boost()
                active_futs = [f for f in (fut_a, fut_b, *prebuild_fut_box) if f is not None and not f.done()]
                if active_futs:
                    concurrent.futures.wait(active_futs, timeout=CANCEL_DRAIN_TIMEOUT_SECS)
            if lane_a_result is None and fut_a is not None and fut_a.done() and not fut_a.cancelled():
                try:
                    lane_a_result = fut_a.result()
                except BaseException:
                    pass
            if lane_b_result is None and fut_b is not None and fut_b.done() and not fut_b.cancelled():
                try:
                    lane_b_result = fut_b.result()
                except BaseException:
                    pass
            total = time.monotonic() - started
            pb_state = str(prebuild["state"])
            rc_u = int(prebuild["rc"])
            secs_u = float(prebuild["secs"])
            out_u = str(prebuild["out"])

            if pb_state == "done":
                _print_block(f"=== Prebuild zan-updater (rc={rc_u}, {secs_u:.1f}s) ===", out_u)
                pb_summary = f"prebuild updater {secs_u:.1f}s (rc={rc_u})"
            elif pb_state == "error":
                _print_block(f"=== Prebuild zan-updater (error, {secs_u:.1f}s) ===", out_u)
                pb_summary = f"prebuild updater {secs_u:.1f}s (error)"
            elif pb_state == "running":
                _print_block("=== Prebuild zan-updater (incomplete) ===", out_u)
                pb_summary = "prebuild updater incomplete"
            else:
                pb_summary = "prebuild updater not_started"

            if lane_a_result is not None:
                rc_a, out_a, secs_a = lane_a_result
                _print_block(f"=== Lane A: Pion tests, Remote GPU DLLs & WARP E2E (rc={rc_a}, {secs_a:.1f}s) ===", out_a)
                lane_a_summary = f"Lane A {secs_a:.1f}s (rc={rc_a})"
            else:
                lane_a_summary = "Lane A incomplete"
            if lane_b_result is not None:
                rc_b, out_b, secs_b = lane_b_result
                _print_block(f"=== Lane B: Offline C++20 & Python tests (rc={rc_b}, {secs_b:.1f}s) ===", out_b)
                lane_b_summary = f"Lane B {secs_b:.1f}s (rc={rc_b})"
            else:
                lane_b_summary = "Lane B incomplete"
            with _PRINT_LOCK:
                print(
                    f"WIN_CI_LANES: {pb_summary}, {lane_a_summary}, {lane_b_summary}, total {total:.1f}s",
                    flush=True,
                )
            all_done = all(f.done() for f in (fut_a, fut_b, *prebuild_fut_box) if f is not None)
            pool.shutdown(wait=all_done or not interrupted, cancel_futures=interrupted)

    assert lane_a_result is not None and lane_b_result is not None
    rc_a = lane_a_result[0]
    rc_b = lane_b_result[0]
    rc_u = int(prebuild["rc"])
    if rc_a != 0:
        return _normalize_exit_code(rc_a)
    if rc_u != 0:
        return _normalize_exit_code(rc_u)
    if rc_b != 0:
        return _normalize_exit_code(rc_b)
    return 0


def main() -> int:
    _configure_utf8_streams()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows-only", action="store_true")
    args = parser.parse_args()
    return run_win_ci(dict(os.environ, ZAN_WIN_ONLY="1" if args.windows_only else "0"))


if __name__ == "__main__":
    raise SystemExit(main())
