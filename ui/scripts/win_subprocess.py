"""Stdlib-only subprocess output capture via temporary files.

Avoids blocking on `subprocess.PIPE` EOF when an orphan grandchild (such as
MSVC's `vctip.exe` on Windows) inherits stdout/stderr handles and outlives the
direct child process.
"""

from __future__ import annotations

import atexit
from collections.abc import Callable, Mapping, Sequence
import ctypes
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

_PENDING_CLEANUP_LOCK = threading.Lock()
_PENDING_CLEANUP_DIRS: set[str] = set()
_DEFERRED_JOB_HANDLES: list[int] = []
_CREATE_SUSPENDED = 0x00000004
_TH32CS_SNAPTHREAD = 0x00000004
_THREAD_SUSPEND_RESUME = 0x0002
_INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
_JOB_OBJECT_BASIC_ACCOUNTING_INFO_CLASS = 1
_JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
_JOB_OBJECT_EXTENDED_LIMIT_INFO_CLASS = 9


class _THREADENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", ctypes.c_uint32),
        ("cntUsage", ctypes.c_uint32),
        ("th32ThreadID", ctypes.c_uint32),
        ("th32OwnerProcessID", ctypes.c_uint32),
        ("tpBasePri", ctypes.c_int32),
        ("tpDeltaPri", ctypes.c_int32),
        ("dwFlags", ctypes.c_uint32),
    ]


class _JOBOBJECT_BASIC_ACCOUNTING_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("TotalUserTime", ctypes.c_int64),
        ("TotalKernelTime", ctypes.c_int64),
        ("ThisPeriodTotalUserTime", ctypes.c_int64),
        ("ThisPeriodTotalKernelTime", ctypes.c_int64),
        ("TotalPageFaultCount", ctypes.c_uint32),
        ("TotalProcesses", ctypes.c_uint32),
        ("ActiveProcesses", ctypes.c_uint32),
        ("TotalTerminatedProcesses", ctypes.c_uint32),
    ]


class _IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_uint64),
        ("WriteOperationCount", ctypes.c_uint64),
        ("OtherOperationCount", ctypes.c_uint64),
        ("ReadTransferCount", ctypes.c_uint64),
        ("WriteTransferCount", ctypes.c_uint64),
        ("OtherTransferCount", ctypes.c_uint64),
    ]


class _JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("PerProcessUserTimeLimit", ctypes.c_int64),
        ("PerJobUserTimeLimit", ctypes.c_int64),
        ("LimitFlags", ctypes.c_uint32),
        ("MinimumWorkingSetSize", ctypes.c_size_t),
        ("MaximumWorkingSetSize", ctypes.c_size_t),
        ("ActiveProcessLimit", ctypes.c_uint32),
        ("Affinity", ctypes.c_size_t),
        ("PriorityClass", ctypes.c_uint32),
        ("SchedulingClass", ctypes.c_uint32),
    ]


class _JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BasicLimitInformation", _JOBOBJECT_BASIC_LIMIT_INFORMATION),
        ("IoInfo", _IO_COUNTERS),
        ("ProcessMemoryLimit", ctypes.c_size_t),
        ("JobMemoryLimit", ctypes.c_size_t),
        ("PeakProcessMemoryUsed", ctypes.c_size_t),
        ("PeakJobMemoryUsed", ctypes.c_size_t),
    ]


def _win_last_error() -> int:
    fn = getattr(ctypes, "get_last_error", None)
    return int(fn()) if fn is not None else 0


def _win_kernel32():
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
    k32.CreateJobObjectW.restype = ctypes.c_void_p
    k32.SetInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
    k32.SetInformationJobObject.restype = ctypes.c_int
    k32.QueryInformationJobObject.argtypes = [
        ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32),
    ]
    k32.QueryInformationJobObject.restype = ctypes.c_int
    k32.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    k32.AssignProcessToJobObject.restype = ctypes.c_int
    k32.TerminateJobObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    k32.TerminateJobObject.restype = ctypes.c_int
    k32.CreateToolhelp32Snapshot.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    k32.CreateToolhelp32Snapshot.restype = ctypes.c_void_p
    k32.Thread32First.argtypes = [ctypes.c_void_p, ctypes.POINTER(_THREADENTRY32)]
    k32.Thread32First.restype = ctypes.c_int
    k32.Thread32Next.argtypes = [ctypes.c_void_p, ctypes.POINTER(_THREADENTRY32)]
    k32.Thread32Next.restype = ctypes.c_int
    k32.OpenThread.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
    k32.OpenThread.restype = ctypes.c_void_p
    k32.ResumeThread.argtypes = [ctypes.c_void_p]
    k32.ResumeThread.restype = ctypes.c_uint32
    k32.CloseHandle.argtypes = [ctypes.c_void_p]
    k32.CloseHandle.restype = ctypes.c_int
    return k32


def _win_create_job() -> tuple[int | None, str | None]:
    try:
        k32 = _win_kernel32()
        job = k32.CreateJobObjectW(None, None)
        if not job:
            return None, f"CreateJobObjectW failed (winerr={ctypes.get_last_error()})"
        info = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
        info.BasicLimitInformation.LimitFlags = _JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        ok = k32.SetInformationJobObject(
            job, _JOB_OBJECT_EXTENDED_LIMIT_INFO_CLASS, ctypes.byref(info), ctypes.sizeof(info),
        )
        if not ok:
            err = ctypes.get_last_error()
            k32.CloseHandle(job)
            return None, f"SetInformationJobObject(KILL_ON_JOB_CLOSE) failed (winerr={err})"
        return int(job), None
    except (AttributeError, OSError) as exc:
        return None, f"Windows Job Object unavailable ({exc})"


def _win_assign_job(job: int, proc: subprocess.Popen[bytes]) -> str | None:
    try:
        k32 = _win_kernel32()
        handle = getattr(proc, "_handle", None)
        if not handle:
            return "process handle unavailable for AssignProcessToJobObject"
        if not k32.AssignProcessToJobObject(job, int(handle)):
            return f"AssignProcessToJobObject failed (winerr={ctypes.get_last_error()})"
        return None
    except (AttributeError, OSError) as exc:
        return f"AssignProcessToJobObject failed ({exc})"


def _win_resume_process_threads(pid: int) -> str | None:
    try:
        k32 = _win_kernel32()
        snap = k32.CreateToolhelp32Snapshot(_TH32CS_SNAPTHREAD, 0)
        if not snap or snap == _INVALID_HANDLE_VALUE:
            return f"CreateToolhelp32Snapshot failed (winerr={ctypes.get_last_error()})"
        resumed = 0
        errors: list[str] = []
        try:
            entry = _THREADENTRY32()
            entry.dwSize = ctypes.sizeof(_THREADENTRY32)
            ok = k32.Thread32First(snap, ctypes.byref(entry))
            while ok:
                if entry.th32OwnerProcessID == pid:
                    th = k32.OpenThread(_THREAD_SUSPEND_RESUME, 0, entry.th32ThreadID)
                    if not th:
                        errors.append(f"OpenThread({entry.th32ThreadID}) failed (winerr={ctypes.get_last_error()})")
                    else:
                        try:
                            prev = k32.ResumeThread(th)
                            if prev == 0xFFFFFFFF:
                                errors.append(f"ResumeThread({entry.th32ThreadID}) failed (winerr={ctypes.get_last_error()})")
                            else:
                                resumed += 1
                        finally:
                            k32.CloseHandle(th)
                entry.dwSize = ctypes.sizeof(_THREADENTRY32)
                ok = k32.Thread32Next(snap, ctypes.byref(entry))
        finally:
            k32.CloseHandle(snap)
        if errors:
            return "; ".join(errors)
        if resumed == 0:
            return f"no threads found to resume for pid={pid}"
        return None
    except (AttributeError, OSError) as exc:
        return f"resume threads failed ({exc})"


def _win_job_active_processes(job: int) -> tuple[int | None, str | None]:
    try:
        k32 = _win_kernel32()
        acct = _JOBOBJECT_BASIC_ACCOUNTING_INFORMATION()
        if not k32.QueryInformationJobObject(
            job, _JOB_OBJECT_BASIC_ACCOUNTING_INFO_CLASS, ctypes.byref(acct), ctypes.sizeof(acct), None,
        ):
            return None, f"QueryInformationJobObject failed (winerr={ctypes.get_last_error()})"
        return int(acct.ActiveProcesses), None
    except (AttributeError, OSError) as exc:
        return None, f"QueryInformationJobObject failed ({exc})"


def _win_close_job(job: int, *, disarm: bool = False) -> None:
    try:
        k32 = _win_kernel32()
        if disarm:
            info = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
            info.BasicLimitInformation.LimitFlags = 0
            ok = k32.SetInformationJobObject(
                job, _JOB_OBJECT_EXTENDED_LIMIT_INFO_CLASS, ctypes.byref(info), ctypes.sizeof(info),
            )
            if not ok:
                err = _win_last_error()
                print(
                    f"[win-subprocess] WARNING: SetInformationJobObject(disarm) failed (winerr={err}); "
                    "deferring job CloseHandle until process exit",
                    file=sys.stderr,
                    flush=True,
                )
                with _PENDING_CLEANUP_LOCK:
                    _DEFERRED_JOB_HANDLES.append(job)
                return
        if not k32.CloseHandle(job):
            err = _win_last_error()
            print(f"[win-subprocess] WARNING: CloseHandle(job) failed (winerr={err})", file=sys.stderr, flush=True)
    except (AttributeError, OSError) as exc:
        print(f"[win-subprocess] WARNING: closing job handle failed ({exc})", file=sys.stderr, flush=True)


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


def kill_process_tree(
    proc: subprocess.Popen[bytes],
    *,
    job_handle: int | None = None,
    job_error: str | None = None,
) -> tuple[bool, str]:
    """Terminate `proc` and its entire descendant process tree without using subprocess.PIPE.

    Returns `(clean, detail)` so callers never silently swallow tree-cleanup failures.
    """
    already_exited = proc.poll() is not None
    if os.name == "nt":
        reasons: list[str] = []
        if job_error:
            reasons.append(job_error)
        if job_handle is not None:
            term_ok = False
            active: int | None = None
            try:
                k32 = _win_kernel32()
                term_ok = bool(k32.TerminateJobObject(job_handle, 1))
                if not term_ok:
                    reasons.append(f"TerminateJobObject failed (winerr={ctypes.get_last_error()})")
                else:
                    deadline = time.monotonic() + 1.0
                    while True:
                        active, qerr = _win_job_active_processes(job_handle)
                        if qerr is not None:
                            reasons.append(qerr)
                            break
                        if active == 0 or time.monotonic() >= deadline:
                            break
                        time.sleep(0.02)
                    if active is not None and active > 0:
                        reasons.append(f"job still had ActiveProcesses={active} after TerminateJobObject")
            except (AttributeError, OSError) as exc:
                reasons.append(f"TerminateJobObject failed ({exc})")
            finally:
                _win_close_job(job_handle, disarm=False)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                reasons.append("proc.wait timed out after TerminateJobObject")
            if term_ok and active == 0 and not reasons and proc.poll() is not None:
                return True, "job object terminated"
        elif already_exited:
            if reasons:
                return False, "; ".join(reasons)
            return True, "process already exited"

        tk_rc: int | None = None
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
            reasons.append(f"taskkill failed ({exc})")
        if tk_rc not in (None, 0):
            reasons.append(f"taskkill exited rc={tk_rc}")
        if proc.poll() is None:
            try:
                proc.kill()
            except OSError as exc:
                reasons.append(f"fallback kill failed ({exc})")
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            reasons.append("proc.wait timed out")
        if proc.poll() is None:
            reasons.append("process still alive")
        if reasons:
            return False, "; ".join(reasons)
        return True, "process tree terminated"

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
        return False, f"process group {pgid} still has surviving members after SIGKILL"
    return True, "process tree terminated"


def _cleanup_pending_dirs() -> None:
    with _PENDING_CLEANUP_LOCK:
        dirs = list(_PENDING_CLEANUP_DIRS)
        jobs = list(_DEFERRED_JOB_HANDLES)
        _DEFERRED_JOB_HANDLES.clear()
    for job in jobs:
        _win_close_job(job, disarm=False)
    for path in dirs:
        shutil.rmtree(path, ignore_errors=True)
        if not os.path.exists(path):
            with _PENDING_CLEANUP_LOCK:
                _PENDING_CLEANUP_DIRS.discard(path)


atexit.register(_cleanup_pending_dirs)


def _read_bounded_bytes(path: str, end_size: int) -> bytes:
    with open(path, "rb") as rf:
        return rf.read(end_size)


def _decode_universal_newlines(data: bytes) -> str:
    return data.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")


def _read_bounded_text(path: str, end_size: int) -> str:
    return _decode_universal_newlines(_read_bounded_bytes(path, end_size))


def _run_popen_bounded(
    cmd_list: list[str],
    *,
    cwd: str | Path | None,
    env: dict[str, str] | None,
    stdout: object,
    stderr: object,
    timeout: float,
) -> tuple[subprocess.CompletedProcess[object], bool, str | None]:
    job_handle: int | None = None
    job_error: str | None = None
    if os.name == "nt":
        job_handle, job_error = _win_create_job()
        flags = subprocess.CREATE_NEW_PROCESS_GROUP | (_CREATE_SUSPENDED if job_handle is not None else 0)
        popen_kwargs: dict[str, object] = {"creationflags": flags}
    else:
        popen_kwargs = {"start_new_session": True}
    try:
        proc = subprocess.Popen(
            cmd_list,
            cwd=cwd,
            env=env,
            stdout=stdout,
            stderr=stderr,
            **popen_kwargs,
        )
    except BaseException:
        if job_handle is not None:
            _win_close_job(job_handle, disarm=True)
        raise
    if job_handle is not None:
        assign_err = _win_assign_job(job_handle, proc)
        resume_err = None if assign_err is not None else _win_resume_process_threads(proc.pid)
        if assign_err is not None or resume_err is not None:
            launch_err = assign_err or resume_err
            kill_process_tree(proc, job_handle=job_handle, job_error=launch_err)
            job_handle = None
            raise OSError(f"Failed to start process inside Windows Job Object: {launch_err}")
    deadline = time.monotonic() + timeout
    timed_out = False
    cleanup_warning: str | None = None
    rc = 1
    try:
        while True:
            polled = proc.poll()
            if polled is not None:
                rc = polled
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                break
            try:
                rc = proc.wait(timeout=min(0.05, remaining))
                break
            except subprocess.TimeoutExpired:
                pass
        if timed_out:
            clean, detail = kill_process_tree(proc, job_handle=job_handle, job_error=job_error)
            job_handle = None
            if not clean:
                cleanup_warning = detail
                print(f"[win-subprocess] WARNING: process tree cleanup failed: {detail}", file=sys.stderr, flush=True)
    except BaseException:
        clean, detail = kill_process_tree(proc, job_handle=job_handle, job_error=job_error)
        job_handle = None
        if not clean:
            print(f"[win-subprocess] WARNING: process tree cleanup failed: {detail}", file=sys.stderr, flush=True)
        raise
    finally:
        if job_handle is not None:
            _win_close_job(job_handle, disarm=True)
    return subprocess.CompletedProcess(cmd_list, rc), timed_out, cleanup_warning


def _run_capture_raw(
    cmd: Sequence[str],
    *,
    cwd: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    stderr_mode: str = "merge",
    prefix: str = "zan_capture_",
    timeout: float | None = None,
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> tuple[subprocess.CompletedProcess[object], bytes, bytes | None, bool]:
    """Low-level temp-file output capture shared by `run_capture` and `run_capture_bytes`.

    `stderr_mode` is one of `"merge"` (`stderr=subprocess.STDOUT`), `"separate"` (dedicated
    `err.log`), or `"inherit"` (`stderr=None`, leaving stderr attached to the parent).
    Closes write handle(s) immediately after the direct child exits, snapshots byte size(s),
    and reads bounded bytes through independent read-only handle(s) so late orphan grandchild
    writes append at their own kernel offset without overwriting `0..end_size`.
    """
    if stderr_mode not in ("merge", "separate", "inherit"):
        raise ValueError(f"Unsupported stderr_mode: {stderr_mode!r}")
    if timeout is not None and runner is not None:
        raise ValueError("Cannot combine custom runner with timeout in run_capture")
    cmd_list = list(cmd)
    run_fn = subprocess.run if runner is None else runner
    env_dict = None if env is None else dict(env)
    use_bounded_popen = timeout is not None and runner is None
    tmp_dir = tempfile.mkdtemp(prefix=prefix)
    out_path = os.path.join(tmp_dir, "out.log")
    err_path = os.path.join(tmp_dir, "err.log") if stderr_mode == "separate" else None
    timed_out = False
    cleanup_warning: str | None = None
    try:
        with open(out_path, "wb") as out_file:
            if err_path is not None:
                with open(err_path, "wb") as err_file:
                    if use_bounded_popen:
                        assert timeout is not None
                        proc, timed_out, cleanup_warning = _run_popen_bounded(
                            cmd_list, cwd=cwd, env=env_dict, stdout=out_file, stderr=err_file, timeout=timeout,
                        )
                    else:
                        proc = run_fn(cmd_list, cwd=cwd, env=env_dict, stdout=out_file, stderr=err_file)
            else:
                stderr_arg = subprocess.STDOUT if stderr_mode == "merge" else None
                if use_bounded_popen:
                    assert timeout is not None
                    proc, timed_out, cleanup_warning = _run_popen_bounded(
                        cmd_list, cwd=cwd, env=env_dict, stdout=out_file, stderr=stderr_arg, timeout=timeout,
                    )
                else:
                    proc = run_fn(cmd_list, cwd=cwd, env=env_dict, stdout=out_file, stderr=stderr_arg)
        out_end = os.path.getsize(out_path)
        out_bytes = _read_bounded_bytes(out_path, out_end)
        if cleanup_warning:
            suffix = (b"" if not out_bytes or out_bytes.endswith(b"\n") else b"\n")
            out_bytes += suffix + f"[cleanup warning: {cleanup_warning}]\n".encode("utf-8")
        err_bytes: bytes | None = None
        if err_path is not None:
            err_end = os.path.getsize(err_path)
            err_bytes = _read_bounded_bytes(err_path, err_end)
        return proc, out_bytes, err_bytes, timed_out
    finally:
        # On Windows an orphan grandchild may still hold out.log open; ignore_errors avoids
        # PermissionError and records the directory for best-effort cleanup at process exit.
        shutil.rmtree(tmp_dir, ignore_errors=True)
        if os.path.exists(tmp_dir):
            with _PENDING_CLEANUP_LOCK:
                _PENDING_CLEANUP_DIRS.add(tmp_dir)


def run_capture_bytes(
    cmd: Sequence[str],
    *,
    cwd: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    capture_stderr: bool = False,
    prefix: str = "zan_capture_",
    timeout: float | None = None,
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> subprocess.CompletedProcess[bytes]:
    """Run `cmd` capturing raw `bytes` stdout (and optional stderr) via temporary files."""
    cmd_list = list(cmd)
    proc, out_bytes, err_bytes, timed_out = _run_capture_raw(
        cmd_list,
        cwd=cwd,
        env=env,
        stderr_mode="separate" if capture_stderr else "inherit",
        prefix=prefix,
        timeout=timeout,
        runner=runner,
    )
    if len(out_bytes) == 0 and isinstance(proc.stdout, bytes):
        out_bytes = proc.stdout
    if capture_stderr and err_bytes is not None and len(err_bytes) == 0 and isinstance(proc.stderr, bytes):
        err_bytes = proc.stderr
    if timed_out:
        assert timeout is not None
        raise subprocess.TimeoutExpired(cmd_list, timeout, output=out_bytes, stderr=err_bytes)
    return subprocess.CompletedProcess(cmd_list, proc.returncode, stdout=out_bytes, stderr=err_bytes)


def run_capture(
    cmd: Sequence[str],
    *,
    cwd: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    check: bool = False,
    merge_stderr: bool = True,
    prefix: str = "zan_capture_",
    timeout: float | None = None,
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> subprocess.CompletedProcess[str]:
    """Run `cmd` capturing output via temporary files rather than `subprocess.PIPE`.

    Avoids blocking on pipe EOF when an orphan grandchild (such as MSVC's `vctip.exe`
    on Windows) inherits stdout/stderr handles and outlives the direct child.
    """
    cmd_list = list(cmd)
    proc, out_bytes, err_bytes, timed_out = _run_capture_raw(
        cmd_list,
        cwd=cwd,
        env=env,
        stderr_mode="merge" if merge_stderr else "separate",
        prefix=prefix,
        timeout=timeout,
        runner=runner,
    )
    if len(out_bytes) == 0 and isinstance(proc.stdout, str):
        stdout_text = proc.stdout
    else:
        stdout_text = _decode_universal_newlines(out_bytes)
    stderr_text: str | None = None
    if not merge_stderr:
        if err_bytes is not None and len(err_bytes) == 0 and isinstance(proc.stderr, str):
            stderr_text = proc.stderr
        else:
            stderr_text = _decode_universal_newlines(err_bytes or b"")
    if timed_out:
        assert timeout is not None
        raise subprocess.TimeoutExpired(cmd_list, timeout, output=stdout_text, stderr=stderr_text)
    if check and proc.returncode != 0:
        raise subprocess.CalledProcessError(
            proc.returncode, cmd_list, output=stdout_text, stderr=stderr_text,
        )
    return subprocess.CompletedProcess(cmd_list, proc.returncode, stdout=stdout_text, stderr=stderr_text)
