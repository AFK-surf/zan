"""Isolate Crashpad and verify its effective database in the live handler."""
import os
from pathlib import Path
import sys
import time

import psutil


# The crash handler outlives the browser and writes any last dump in that time.
# It was gone 0.02 s (macOS) to 0.3 s (Windows) after the browser when measured.
WIND_DOWN = 2


def environment(profile):
    database = profile.resolve() / "Crashpad"
    database.mkdir(exist_ok=True)
    return {**os.environ, "BREAKPAD_DUMP_LOCATION": str(database)}


def no_dumps(profile):
    dumps = list(profile.rglob("*.dmp"))
    if dumps:
        raise RuntimeError(f"Crash dumps in isolated profile: {dumps}")


def verify_handler(pid, profile):
    root = psutil.Process(pid)
    expected = (profile / "Crashpad").resolve()
    deadline = time.monotonic() + 12
    while root.is_running() and time.monotonic() < deadline:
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
            if not args or not ("crashpad" in Path(args[0]).name.lower() or "--type=crashpad-handler" in args):
                continue
            for arg in args:
                if arg.startswith("--database="):
                    database = Path(arg.split("=", 1)[1]).resolve()
                    if database == expected and database.is_dir():
                        print(f"Crashpad handler {proc.pid}: --database={database}", flush=True)
                        return
                    if descendant:
                        raise RuntimeError(f"Crashpad database outside fixture: {database}")
        time.sleep(.1)
    raise RuntimeError(f"No live Crashpad handler with --database={expected}")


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
