"""Stdlib-only subprocess output capture via temporary files.

Avoids blocking on `subprocess.PIPE` EOF when an orphan grandchild (such as
MSVC's `vctip.exe` on Windows) inherits stdout/stderr handles and outlives the
direct child process.
"""

from __future__ import annotations

import atexit
from collections.abc import Callable, Mapping, Sequence
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading

_PENDING_CLEANUP_LOCK = threading.Lock()
_PENDING_CLEANUP_DIRS: set[str] = set()


def _cleanup_pending_dirs() -> None:
    with _PENDING_CLEANUP_LOCK:
        dirs = list(_PENDING_CLEANUP_DIRS)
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


def _run_capture_raw(
    cmd: Sequence[str],
    *,
    cwd: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    stderr_mode: str = "merge",
    prefix: str = "zan_capture_",
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> tuple[subprocess.CompletedProcess[object], bytes, bytes | None]:
    """Low-level temp-file output capture shared by `run_capture` and `run_capture_bytes`.

    `stderr_mode` is one of `"merge"` (`stderr=subprocess.STDOUT`), `"separate"` (dedicated
    `err.log`), or `"inherit"` (`stderr=None`, leaving stderr attached to the parent).
    Closes write handle(s) immediately after the direct child exits, snapshots byte size(s),
    and reads bounded bytes through independent read-only handle(s) so late orphan grandchild
    writes append at their own kernel offset without overwriting `0..end_size`.
    """
    if stderr_mode not in ("merge", "separate", "inherit"):
        raise ValueError(f"Unsupported stderr_mode: {stderr_mode!r}")
    cmd_list = list(cmd)
    run_fn = subprocess.run if runner is None else runner
    tmp_dir = tempfile.mkdtemp(prefix=prefix)
    out_path = os.path.join(tmp_dir, "out.log")
    err_path = os.path.join(tmp_dir, "err.log") if stderr_mode == "separate" else None
    try:
        with open(out_path, "wb") as out_file:
            if err_path is not None:
                with open(err_path, "wb") as err_file:
                    proc = run_fn(
                        cmd_list,
                        cwd=cwd,
                        env=None if env is None else dict(env),
                        stdout=out_file,
                        stderr=err_file,
                    )
            else:
                stderr_arg = subprocess.STDOUT if stderr_mode == "merge" else None
                proc = run_fn(
                    cmd_list,
                    cwd=cwd,
                    env=None if env is None else dict(env),
                    stdout=out_file,
                    stderr=stderr_arg,
                )
        out_end = os.path.getsize(out_path)
        out_bytes = _read_bounded_bytes(out_path, out_end)
        err_bytes: bytes | None = None
        if err_path is not None:
            err_end = os.path.getsize(err_path)
            err_bytes = _read_bounded_bytes(err_path, err_end)
        return proc, out_bytes, err_bytes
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
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> subprocess.CompletedProcess[bytes]:
    """Run `cmd` capturing raw `bytes` stdout (and optional stderr) via temporary files."""
    cmd_list = list(cmd)
    proc, out_bytes, err_bytes = _run_capture_raw(
        cmd_list,
        cwd=cwd,
        env=env,
        stderr_mode="separate" if capture_stderr else "inherit",
        prefix=prefix,
        runner=runner,
    )
    if len(out_bytes) == 0 and isinstance(proc.stdout, bytes):
        out_bytes = proc.stdout
    if capture_stderr and err_bytes is not None and len(err_bytes) == 0 and isinstance(proc.stderr, bytes):
        err_bytes = proc.stderr
    return subprocess.CompletedProcess(cmd_list, proc.returncode, stdout=out_bytes, stderr=err_bytes)


def run_capture(
    cmd: Sequence[str],
    *,
    cwd: str | Path | None = None,
    env: Mapping[str, str] | None = None,
    check: bool = False,
    merge_stderr: bool = True,
    prefix: str = "zan_capture_",
    runner: Callable[..., subprocess.CompletedProcess[object]] | None = None,
) -> subprocess.CompletedProcess[str]:
    """Run `cmd` capturing output via temporary files rather than `subprocess.PIPE`.

    Avoids blocking on pipe EOF when an orphan grandchild (such as MSVC's `vctip.exe`
    on Windows) inherits stdout/stderr handles and outlives the direct child.
    """
    cmd_list = list(cmd)
    proc, out_bytes, err_bytes = _run_capture_raw(
        cmd_list,
        cwd=cwd,
        env=env,
        stderr_mode="merge" if merge_stderr else "separate",
        prefix=prefix,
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
    if check and proc.returncode != 0:
        raise subprocess.CalledProcessError(
            proc.returncode, cmd_list, output=stdout_text, stderr=stderr_text,
        )
    return subprocess.CompletedProcess(cmd_list, proc.returncode, stdout=stdout_text, stderr=stderr_text)
