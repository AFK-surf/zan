"""Check real session recovery on a cold native launch without DevTools."""
from collections import Counter
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
import json
from socketserver import ThreadingTCPServer
import subprocess
import sys
import threading
import time

import psutil

from crashpad import WIND_DOWN, environment, no_dumps, verify_handler
from userdata import read, scratch, settle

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
        prefs = json.loads(read(default / "Preferences") or "{}")
        marker = prefs.get("profile", {}).get("exit_type")
    except json.JSONDecodeError as error:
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


@contextmanager
def native_launch(exe, profile, lib, *extra):
    if sys.platform == "win32":
        from windows import DesktopInput
    else:
        from mac import DesktopInput

    # A URL or automation switch on the second launch bypasses product recovery.
    args = [exe, "--user-data-dir=" + str(profile)]
    if lib:
        args.append("--zan-invar-lib=" + str(lib))
    with subprocess.Popen([*args, *extra], env=environment(profile)) as proc:
        failed = True

        def end():
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)

        def dumps():
            time.sleep(WIND_DOWN)
            no_dumps(profile)

        try:
            verify_handler(proc.pid, profile)
            yield proc, DesktopInput(proc.pid)
            failed = False
        finally:
            settle(failed, end, dumps)


def address(server, route):
    return f"127.0.0.1:{server.server_address[1]}{route}"


def save_session(exe, profile, lib, server, until):
    urls = ["http://" + address(server, route) for route in TITLES]
    # An existing user returning after a crash must skip first-run onboarding.
    (profile / "First Run").touch()
    with native_launch(exe, profile, lib, "--no-first-run", urls[0]) as (proc, desktop):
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
            # Encrypted journals must grow in the very same file across navigation.
            appended = any(size > first["encrypted"].get(name, size) for name, size in encrypted.items())
            with server.lock:
                return (all(server.hits[route] for route in TITLES) and marker == "Crashed"
                        and ([True, True] in sessions.values() or appended))

        try:
            until("second navigation saved with exit_type Crashed", fixture_ready, proc, 45)
        except RuntimeError:
            print("Fixture state:", fixture_state(profile, urls), dict(server.hits), flush=True)
            raise
        until("initial renderer and GPU", lambda: roles(proc.pid), proc)
        no_dumps(profile)
        old = psutil.Process(proc.pid).children(recursive=True)
        print("Session checkpoints:", first, fixture_state(profile, urls), flush=True)
        proc.kill()
        if proc.wait(timeout=12) == 0:
            raise RuntimeError("Expected abrupt exit")
        _, alive = psutil.wait_procs(old, timeout=10)
        if alive:
            raise RuntimeError(f"Previous browser still has live helper PIDs: {[p.pid for p in alive]}")


def recovery_failure(profile, server, before, buttons, windows):
    labels = [label for label, _ in buttons]
    with server.lock:
        requests = {route: [before[route], server.hits[route]] for route in TITLES}
    evidence = {
        "matches": {route: labels.count(title) for route, title in TITLES.items()},
        "placeholders": {route: labels.count(address(server, route)) for route in TITLES},
        "windows": [name[:80] for name in windows[:4]],
        "buttons": [label[:80] for label in labels[:12]],
        "requests_before_after": requests,
        "first_run_sentinel": (profile / "First Run").is_file(),
    }
    try:
        prefs = json.loads(read(profile / "Default" / "Preferences") or "{}")
        marker = prefs.get("profile", {}).get("exit_type")
        evidence["exit_type"] = marker[:32] if isinstance(marker, str) else None
        events = prefs.get("sessions", {}).get("event_log", [])
        evidence["event_log"] = [
            {"type": event.get("type") if isinstance(event.get("type"), int) else None,
             "crashed": event.get("crashed") if isinstance(event.get("crashed"), bool) else None}
            for event in events[-6:] if isinstance(event, dict)
        ]
    except (OSError, ValueError, AttributeError, TypeError) as error:
        evidence["preferences_error"] = type(error).__name__
    print("Cold launch:", json.dumps(evidence), flush=True)


def native_restart(exe, profile, lib, server, until):
    with server.lock:
        before = server.hits.copy()
    with native_launch(exe, profile, lib) as (proc, desktop):
        buttons, windows = [], []

        def active():
            nonlocal windows
            windows = desktop.window_titles()
            matches = [route for name in windows for route, title in TITLES.items()
                       if name == title or name.startswith((title + " - ", title + " – ", title + " — "))]
            return matches[0] if len(matches) == 1 else None

        def rows():
            nonlocal buttons
            buttons = desktop.tab_buttons()
            result = {}
            for route, title in TITLES.items():
                # macOS may show a deferred tab's address until the first click.
                labels = (title, address(server, route))
                matches = [(label, node) for label, node in buttons if label in labels]
                if len(matches) != 1:
                    return None
                result[route] = matches[0]
            return result

        def ready():
            tabs = rows()
            current = active() if tabs else None
            if current and tabs[current][0] == TITLES[current]:
                return current, tabs

        def selected(route):
            tabs = rows()
            if not tabs or any(tabs[key][0] != title for key, title in TITLES.items()):
                return None
            if active() == route:
                with server.lock:
                    if server.hits[route] > before[route]:
                        return tabs

        try:
            until("native tab list after cold launch", lambda: desktop.find("Tabs"), proc, 30)
            initial = until("native GPU and renderer", lambda: roles(proc.pid), proc)
            current, tabs = until("both restored tab rows and initial active tab", ready, proc)
            other, = [route for route in TITLES if route != current]
            # Activate the deferred row before requiring its final title. A
            # preloaded request alone cannot prove that either click switched tabs.
            desktop.click(tabs[other][1])
            tabs = until("active tab " + TITLES[other], lambda: selected(other), proc)
            desktop.click(tabs[current][1])
            until("active tab " + TITLES[current], lambda: selected(current), proc)
            with server.lock:
                if not all(server.hits[route] > before[route] for route in TITLES):
                    raise RuntimeError("Missing request after restoring both tabs")
        except Exception:
            # Report the last observation without querying a stale or dead UI again.
            recovery_failure(profile, server, before, buttons, windows)
            raise
        final = roles(proc.pid)
        if not final or final["--type=gpu-process"] != initial["--type=gpu-process"]:
            raise RuntimeError("Native browser process tree changed during recovery")
        no_dumps(profile)
        desktop.quit_browser()
        if proc.wait(timeout=15) != 0:
            raise RuntimeError("Native browser exited uncleanly after verification")


def verify_recovery(exe, lib, until):
    # HTTPServer would block on reverse DNS for the unused loopback hostname.
    with ThreadingTCPServer(("127.0.0.1", 0), Page) as server:
        server.daemon_threads = True
        server.hits, server.lock = Counter(), threading.Lock()
        serving = threading.Thread(target=server.serve_forever, daemon=True)
        serving.start()
        try:
            with scratch("zan-unclean-") as profile:
                save_session(exe, profile, lib, server, until)
                native_restart(exe, profile, lib, server, until)
        finally:
            server.shutdown()
            serving.join()
    print("PASS both native rows and both fresh loopback requests after abrupt exit", flush=True)
