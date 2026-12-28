"""A disposable user-data directory whose files Chromium holds a little longer than it runs: read, close, delete."""
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import stat
import sys
import tempfile
import time


def read(path):
    """Text of a file Chromium may be writing, or None while it is absent or held."""
    try:
        return path.read_text(encoding="utf8")
    except FileNotFoundError:
        return None
    except PermissionError as error:
        # Windows denies an open while Chromium is writing or replacing the file.
        # Callers poll, and pass only on a later positive read.
        if sys.platform != "win32" or getattr(error, "winerror", None) not in (None, 5, 32, 33):
            raise
        return None


def settle(failed, *steps):
    """Run every closing step, whatever the ones before it did.

    After a passing run the first fault becomes the run's failure. After a
    failing one faults are only printed, so the failure already on its way out
    stays the one reported.
    """
    first = None
    for step in steps:
        try:
            step()
        except Exception as error:
            if failed or first is not None:
                print(f"Also failed while closing: {type(error).__name__}: {error}", flush=True)
            else:
                first = error
    if first is not None:
        raise first


def holders(path):
    """Processes the Windows Restart Manager reports as having this file open."""
    if sys.platform != "win32":
        return []
    import ctypes
    from ctypes import byref, wintypes

    class ProcessInfo(ctypes.Structure):  # RM_PROCESS_INFO
        _fields_ = [("pid", wintypes.DWORD), ("started", wintypes.FILETIME),
                    ("app", wintypes.WCHAR * 256), ("service", wintypes.WCHAR * 64),
                    ("kind", ctypes.c_int), ("status", wintypes.ULONG),
                    ("session", wintypes.DWORD), ("restartable", wintypes.BOOL)]

    try:
        manager = ctypes.WinDLL("rstrtmgr")
    except OSError:
        return []
    session, key = wintypes.DWORD(), ctypes.create_unicode_buffer(33)
    if manager.RmStartSession(byref(session), 0, key):
        return []
    try:
        files = (wintypes.LPCWSTR * 1)(os.fspath(path))
        needed, count, reasons = wintypes.UINT(), wintypes.UINT(16), wintypes.DWORD()
        infos = (ProcessInfo * 16)()
        if (manager.RmRegisterResources(session, 1, files, 0, None, 0, None)
                or manager.RmGetList(session, byref(needed), byref(count), infos, byref(reasons))):
            return []
        return [f"{info.app} {info.pid}" for info in infos[:count.value]]
    finally:
        manager.RmEndSession(session)


def remove(directory, seconds=10, sleep=time.sleep, clock=time.monotonic):
    """Delete the directory, waiting out whoever is still letting go of a file in it.

    The browser's children and crash handler exit a little after it, on their
    own, and on Windows hold files here until then; so may a scanner. Past
    `seconds` the files that remain are named with the processes holding them.
    """
    handler = "onexc" if sys.version_info >= (3, 12) else "onerror"
    end, pause = clock() + seconds, .05
    while True:
        held = {}

        def keep(_function, path, error):
            if not isinstance(error, BaseException):
                error = error[1]
            if isinstance(error, FileNotFoundError):
                return
            held[path] = error
            if sys.platform == "win32":
                try:
                    # Waiting never frees a read-only file: clear the attribute for the next pass.
                    os.chmod(path, stat.S_IWRITE)
                except OSError:
                    pass

        shutil.rmtree(os.fspath(directory), **{handler: keep})
        if not held:
            return
        if clock() >= end:
            # A directory is only kept by what is left inside it.
            leaves = sorted(p for p in held if not any(q.startswith(os.path.join(p, "")) for q in held))
            lines = [f"  {held[p]}; held by {holders(p) or 'no known process'}" for p in leaves[:8]]
            if len(leaves) > 8:
                lines.append(f"  and {len(leaves) - 8} more")
            raise RuntimeError("\n".join([f"Could not delete {directory} in {seconds}s:", *lines]))
        sleep(pause)
        pause = min(pause * 2, 1)


@contextmanager
def scratch(prefix):
    """A fresh user-data directory, deleted afterwards without replacing the run's own failure."""
    root = None
    if os.environ.get("ZAN_CAPTURE_CRASHPAD") == "true":
        root = Path(os.environ["RUNNER_TEMP"])
        (root / "zan-fixtures").mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=prefix, dir=root / "zan-fixtures" if root else None))
    failed = True
    try:
        yield directory
        failed = False
    finally:
        if failed and root:
            from crash_artifacts import collect
            settle(True, lambda: collect(directory, root / "zan-crashes"))
        def timed_remove():
            t0 = time.monotonic()
            try:
                remove(directory)
            finally:
                print(f"[timing] rmtree {directory.name} ms={(time.monotonic() - t0) * 1000:.0f}", flush=True)
        settle(failed, timed_remove)
