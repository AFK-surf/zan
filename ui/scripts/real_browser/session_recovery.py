"""Check real session recovery on a cold native launch without DevTools."""
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

import psutil

from crashpad import environment, no_dumps, verify_handler

TITLES = {"/first": "First session fixture", "/second": "Second session fixture"}


class Page(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path not in TITLES:
            self.send_error(404)
            return
        with self.server.lock:
            self.server.hits[self.path] += 1
        body = ("<title>" + TITLES[self.path] + "</title>").encode("ascii")
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def fixture_state(profile, urls):
    default = profile / "Default"
    try:
        prefs = json.loads((default / "Preferences").read_text(encoding="utf8"))
        marker = prefs.get("profile", {}).get("exit_type")
    except (OSError, json.JSONDecodeError) as error:
        marker = type(error).__name__
    files = {}
    for session in (default / "Sessions").glob("Session_*"):
        try:
            data = session.read_bytes()
            files[session.name] = [url.encode("ascii") in data for url in urls]
        except OSError as error:
            files[session.name] = type(error).__name__
    encrypted = {}
    for session in (default / "Sessions_Encrypted").glob("Session_*"):
        try:
            encrypted[session.name] = session.stat().st_size
        except FileNotFoundError:
            pass
    return marker, files, encrypted


def roles(pid):
    children = {}
    for process in psutil.Process(pid).children(recursive=True):
        try:
            for arg in process.cmdline():
                if arg in ("--type=gpu-process", "--type=renderer"):
                    children.setdefault(arg, set()).add(process.pid)
        except psutil.NoSuchProcess:
            continue
    return children if len(children) == 2 else None


def native_restart(exe, profile, lib, version, server, until):
    if sys.platform == "win32":
        from windows import DesktopInput
    else:
        from mac import DesktopInput

    # Automation, CDP, headless and explicit URLs suppress product recovery.
    args = [exe, "--user-data-dir=" + str(profile)]
    if lib:
        args.append("--zan-invar-lib=" + str(lib))
    with server.lock:
        before = server.hits.copy()
    with subprocess.Popen(args, env=environment(profile)) as proc:
        try:
            verify_handler(proc.pid, profile)
            desktop = DesktopInput(proc.pid)
            try:
                until("native tab list after cold launch", lambda: desktop.find("Tabs"), proc, 30)
            except RuntimeError:
                print("Cold start first-run sentinel:", (profile / "First Run").is_file(), flush=True)
                if sys.platform == "win32":
                    print("Cold-start process windows:",
                          [(w.class_name(), w.window_text()) for w in desktop.desktop.windows(process=proc.pid)],
                          "Native controls:", desktop.labels(), flush=True)
                raise
            initial = until("native GPU and renderer", lambda: roles(proc.pid), proc)
            deadline = time.monotonic() + 15
            while True:
                matches = {title: desktop.find(title) for title in TITLES.values()}
                if all(len(items) == 1 for items in matches.values()) or time.monotonic() >= deadline:
                    break
                time.sleep(.2)
            if all(len(items) == 1 for items in matches.values()):
                for route, title in TITLES.items():
                    # Loading a restored background tab can be deferred until activation.
                    desktop.click(desktop.find(title)[0])
                    def requested():
                        with server.lock:
                            return server.hits[route] > before[route]
                    until("restored tab requested " + route, requested, proc)
                print("PASS both native rows and both fresh loopback requests", flush=True)
            else:
                rows = desktop.tab_buttons()
                with server.lock:
                    untouched = server.hits == before
                blanks = (["New Tab", "about:blank"], ["New Tab", "New Tab"])
                if (version != "0.4.5-m160.0.8195.19" or any(matches.values()) or not untouched
                        or sorted(rows) not in blanks):
                    raise AssertionError(f"Unexpected restored tabs: {rows}, requests {before} -> {server.hits}")
                print("XFAIL #228: one blank tab replaced both saved tabs on a native cold launch", flush=True)
            final = roles(proc.pid)
            if not final or final["--type=gpu-process"] != initial["--type=gpu-process"]:
                raise RuntimeError("Native browser process tree changed during recovery")
            no_dumps(profile)
            desktop.quit_browser()
            if proc.wait(timeout=15) != 0:
                raise RuntimeError("Native browser exited uncleanly after verification")
            no_dumps(profile)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)


def verify_recovery(exe, lib, version, until):
    with ThreadingHTTPServer(("127.0.0.1", 0), Page) as server:
        server.hits, server.lock = Counter(), threading.Lock()
        serving = threading.Thread(target=server.serve_forever, daemon=True)
        serving.start()
        try:
            urls = [f"http://127.0.0.1:{server.server_port}{route}" for route in TITLES]
            with tempfile.TemporaryDirectory(prefix="zan-unclean-") as directory:
                profile = Path(directory)
                if sys.platform == "win32":
                    from windows import DesktopInput
                else:
                    from mac import DesktopInput
                # This is an existing user returning after a crash. A fresh user-data
                # directory would otherwise enter first-run onboarding on the cold launch.
                (profile / "First Run").touch()
                first_args = [exe, "--user-data-dir=" + str(profile), "--no-first-run"]
                if lib:
                    first_args.append("--zan-invar-lib=" + str(lib))
                with subprocess.Popen([*first_args, urls[0]], env=environment(profile)) as proc:
                    try:
                        verify_handler(proc.pid, profile)
                        desktop = DesktopInput(proc.pid)
                        until("first native fixture tab", lambda: desktop.find(TITLES["/first"]), proc, 30)
                        def first_checkpoint():
                            marker, plain, encrypted = fixture_state(profile, urls)
                            if marker == "Crashed" and (any(size > 8 for size in encrypted.values())
                                                        or [True, False] in plain.values()):
                                return {"encrypted": encrypted}
                        first = until("session file for the first native tab", first_checkpoint, proc, 45)
                        new, = desktop.find("New Tab")
                        desktop.click(new)
                        until("native New Tab address panel", lambda: desktop.find("Omnibox Suggestions"), proc)
                        desktop.text(urls[1])
                        if sys.platform == "win32":
                            desktop.shortcut("{ENTER}")
                        else:
                            desktop.key(36)
                        until("second native fixture tab", lambda: desktop.find(TITLES["/second"]), proc)
                        def fixture_ready():
                            marker, sessions, encrypted = fixture_state(profile, urls)
                            # Encrypted journals cannot be searched for URL bytes. Require the
                            # same live session journal to grow after navigation to the second tab.
                            appended = any(size > first["encrypted"].get(name, size)
                                           for name, size in encrypted.items())
                            with server.lock:
                                return (all(server.hits[route] for route in TITLES) and marker == "Crashed"
                                        and ([True, True] in sessions.values() or appended))
                        try:
                            until("second navigation saved in session journal and Preferences marked Crashed", fixture_ready, proc, 45)
                        except RuntimeError:
                            print("Fixture state:", fixture_state(profile, urls), dict(server.hits),
                                  "session files:", [str(f.relative_to(profile)) for f in profile.rglob("Session*")],
                                  flush=True)
                            raise
                        until("initial renderer and GPU", lambda: roles(proc.pid), proc)
                        no_dumps(profile)
                        old = psutil.Process(proc.pid).children(recursive=True)
                        print("Session checkpoint before and after second tab:", first, fixture_state(profile, urls), flush=True)
                        proc.kill()
                        if proc.wait(timeout=12) == 0:
                            raise RuntimeError("Expected abrupt exit")
                    finally:
                        if proc.poll() is None:
                            try:
                                desktop.quit_browser()
                                proc.wait(timeout=10)
                            except Exception:
                                proc.kill()
                                proc.wait(timeout=10)
                _, alive = psutil.wait_procs(old, timeout=10)
                if alive:
                    raise RuntimeError(f"Previous browser still has live helper PIDs: {[p.pid for p in alive]}")
                native_restart(exe, profile, lib, version, server, until)
        finally:
            server.shutdown()
            serving.join()
