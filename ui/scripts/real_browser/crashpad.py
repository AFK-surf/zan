"""Isolate Crashpad and verify its effective database in the live handler."""
import os
from pathlib import Path
import sys
import time

import psutil


# The crash handler outlives the browser and writes any last dump in that time.
# It was gone 0.02 s (macOS) to 0.3 s (Windows) after the browser when measured.
# WIND_DOWN bounds the wait; a handler that has exited ends it at once.
WIND_DOWN = 2


def environment(profile, *, disable_crash_upload=True):
    database = profile.resolve() / "Crashpad"
    database.mkdir(exist_ok=True)
    env = {**os.environ, "BREAKPAD_DUMP_LOCATION": str(database)}
    if disable_crash_upload:
        env["ZAN_DISABLE_CRASH_UPLOAD"] = "1"
    else:
        env.pop("ZAN_DISABLE_CRASH_UPLOAD", None)
    return env


def no_dumps(profile):
    dumps = list(profile.rglob("*.dmp"))
    if dumps:
        raise RuntimeError(f"Crash dumps in isolated profile: {dumps}")


def handler_database(args):
    """The resolved --database= of a Crashpad handler's command line, or None for any other process."""
    if not args or not ("crashpad" in Path(args[0]).name.lower() or "--type=crashpad-handler" in args):
        return None
    for arg in args:
        if arg.startswith("--database="):
            return Path(arg.split("=", 1)[1]).resolve()
    return None


def verify_handler(pid, profile):
    root = psutil.Process(pid)
    expected = (profile / "Crashpad").resolve()
    deadline = time.monotonic() + 12
    step = 0.025
    while root.is_running() and (now := time.monotonic()) < deadline:
        owned = {p.pid for p in root.children(recursive=True)}
        for proc in psutil.process_iter(["name"]):
            # macOS lets the crash handler detach. Its unique database path and
            # creation after this root's launch identify the test instance.
            descendant = proc.pid in owned
            if not descendant and "crashpad" not in (proc.info["name"] or "").lower():
                continue
            try:
                args = proc.cmdline()
                if proc.create_time() < root.create_time() - 1:
                    continue
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                continue
            database = handler_database(args)
            if database is None:
                continue
            if database == expected and database.is_dir():
                print(f"Crashpad handler {proc.pid}: --database={database}", flush=True)
                return proc
            if descendant:
                raise RuntimeError(f"Crashpad database outside fixture: {database}")
        time.sleep(min(step, deadline - now))
        step = min(step * 1.5, 0.1)
    raise RuntimeError(f"No live Crashpad handler with --database={expected}")


def writers(expected, name=None):
    """Every live Crashpad handler with --database=`expected`, wherever it sits in the process tree.

    Chromium's handler may start a second one on the same database to watch it
    (MonitorSelf), and either may have detached from the other. Only processes
    named like a handler, or like `name` (on Windows the browser executable is
    its own handler), have their command line read: reading every one costs
    about half a second on Windows."""
    found = []
    for proc in psutil.process_iter(["name"]):
        listed = proc.info["name"] or ""
        if "crashpad" not in listed.lower() and listed != name:
            continue
        try:
            if handler_database(proc.cmdline()) == expected:
                found.append(proc)
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    return found


def wind_down(handler, profile, seconds=WIND_DOWN, sleep=time.sleep, clock=time.monotonic):
    """Wait, at most `seconds`, until no Crashpad handler can still write a dump into `profile`.

    That is the handler verify_handler found, any it started, and any other on
    the same database, looked for again after each has exited. Without a
    handler, or when one cannot be listed or waited on, the whole bound is slept.
    """
    start = clock()
    end = start + seconds
    if handler is None:
        sleep(seconds)
        return
    expected = (profile / "Crashpad").resolve()
    try:
        name = handler.name()  # read while verify_handler listed it
    except psutil.Error:
        name = None
    while True:
        try:
            try:
                known = [handler, *handler.children(recursive=True)]
            except psutil.NoSuchProcess:
                known = [handler]
            pending = {}
            for proc in [*known, *writers(expected, name)]:
                if proc.is_running():
                    pending.setdefault(proc.pid, proc)
        except psutil.Error as error:
            print(f"Crashpad handlers unreadable ({type(error).__name__}); waiting out {seconds} s", flush=True)
            sleep(max(0, end - clock()))
            return
        if not pending:
            print(f"Crashpad handler {handler.pid} gone in {clock() - start:.2f} s", flush=True)
            return
        for proc in pending.values():
            try:
                proc.wait(timeout=max(0, end - clock()))
            except psutil.NoSuchProcess:
                continue
            except psutil.TimeoutExpired:
                print(f"Crashpad handler {proc.pid} still running after {seconds} s", flush=True)
                return
            except psutil.Error:
                sleep(max(0, end - clock()))
                return


def reap_stale_handlers(handler, profile):
    """Windows-only opt-in cleanup for Crashpad handlers that outlived browser exit.

    Runs only after `residuals` and `dumps` checks when explicitly opted in, and
    strictly verifies each process's `--database=` points to `profile / "Crashpad"`
    before terminating it so fixture deletion cannot be blocked by inherited handles.
    """
    if sys.platform != "win32" or handler is None:
        return
    expected = (profile / "Crashpad").resolve()
    try:
        name = handler.name()
    except psutil.Error:
        name = None
    try:
        try:
            known = [handler, *handler.children(recursive=True)]
        except psutil.NoSuchProcess:
            known = [handler]
        candidates = {}
        for proc in [*known, *writers(expected, name)]:
            if proc.is_running():
                candidates.setdefault(proc.pid, proc)
    except psutil.Error:
        return
    for proc in candidates.values():
        try:
            if not proc.is_running() or handler_database(proc.cmdline()) != expected:
                continue
        except (psutil.NoSuchProcess, psutil.AccessDenied, psutil.Error):
            continue
        print(
            f"::warning title=Crashpad::Crashpad handler {proc.pid} outlived browser exit on Windows; "
            "terminating so fixture cleanup can proceed (see #1702)",
            flush=True,
        )
        try:
            proc.terminate()
            proc.wait(timeout=2)
        except psutil.NoSuchProcess:
            continue
        except psutil.TimeoutExpired:
            try:
                proc.kill()
                proc.wait(timeout=2)
            except psutil.Error:
                pass
        except psutil.Error:
            pass


if __name__ == "__main__":
    profile = Path(sys.argv[1])
    # The Node navigation smoke owns a separate user-data fixture and
    # removes it itself. Save any dumps seen by its standalone checks here.
    try:
        if len(sys.argv) == 3:
            verify_handler(int(sys.argv[2]), profile)
        no_dumps(profile)
        if len(sys.argv) == 2 and sys.platform == "darwin":
            import frame_intervals
            frame_intervals.check(profile)
    except Exception:
        if os.environ.get("ZAN_CAPTURE_CRASHPAD") == "true" and profile.name == "user-data":
            from crash_artifacts import collect
            from userdata import settle
            settle(True, lambda: collect(profile.parent, Path(os.environ["RUNNER_TEMP"]) / "zan-crashes"))
        raise
