"""Check real session recovery on a cold native launch without DevTools."""
from collections import Counter
from contextlib import contextmanager, nullcontext
from http.server import BaseHTTPRequestHandler
import json
from socketserver import ThreadingTCPServer
import subprocess
import sys
import threading
import time

import psutil

import frame_intervals

from crashpad import environment, no_dumps, verify_handler, wind_down
from userdata import read, scratch, settle

TITLES = {"/first": "First session fixture", "/second": "Second session fixture"}
# Chromium BaseSessionService::ScheduleCommand batches navigation writes with a
# 2.5s kSaveDelay. An early tab-creation metadata write (~60B) can land before
# UpdateTabNavigation for /second, so encrypted journals must both grow enough
# to carry a navigation entry and settle past the save-delay window.
ENCRYPTED_MIN_DELTA = 120
ENCRYPTED_FLUSH_WAIT = 3.0
ENCRYPTED_QUIET_WINDOW = 0.5


def encrypted_deltas(baseline, current):
    """Byte growth per existing encrypted session file since the first checkpoint."""
    return {
        name: size - baseline[name]
        for name, size in current.items()
        if name in baseline
    }


def first_session_checkpoint(plain, encrypted):
    """Return the first-tab session baseline once BaseSessionService flushes it (~2.5s),
    without waiting for Preferences' 10s exit_type=Crashed timer (still required by
    session_flush_status before the abrupt kill)."""
    if any(size > 8 for size in encrypted.values()) or [True, False] in plain.values():
        return {"encrypted": encrypted}
    return None


def session_flush_status(
    marker,
    sessions,
    encrypted,
    baseline_encrypted,
    all_hits,
    *,
    now,
    nav_ready_at,
    last_growth_at,
    min_delta=ENCRYPTED_MIN_DELTA,
    flush_wait=ENCRYPTED_FLUSH_WAIT,
    quiet_window=ENCRYPTED_QUIET_WINDOW,
):
    """Decide whether the second navigation has flushed to disk cleanly."""
    deltas = encrypted_deltas(baseline_encrypted, encrypted)
    if not all_hits:
        return False, "waiting for both loopback page hits", deltas
    if marker != "Crashed":
        return False, f"waiting for exit_type Crashed (got {marker!r})", deltas
    if [True, True] in sessions.values():
        return True, "plaintext session journal contains both URLs", deltas
    if not deltas:
        return False, "waiting for encrypted session file", deltas
    max_delta = max(deltas.values())
    if max_delta < min_delta:
        return (
            False,
            f"waiting for encrypted journal growth >= {min_delta}B (delta={max_delta}B)",
            deltas,
        )
    elapsed = now - nav_ready_at
    if elapsed < flush_wait:
        return (
            False,
            f"waiting for Chromium session save delay ({elapsed:.2f}s/{flush_wait:.2f}s, delta={max_delta}B)",
            deltas,
        )
    quiet = now - last_growth_at
    if quiet < quiet_window:
        return (
            False,
            f"waiting for encrypted journal to settle ({quiet:.2f}s/{quiet_window:.2f}s, delta={max_delta}B)",
            deltas,
        )
    return (
        True,
        f"encrypted journal grew by {max_delta}B and settled after {elapsed:.2f}s",
        deltas,
    )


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
    if sys.platform == "win32":
        args.extend(["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"])
    if lib and sys.platform not in ("darwin", "win32"):
        args.append("--zan-invar-lib=" + str(lib))
    with subprocess.Popen([*args, *extra], env=environment(profile)) as proc:
        failed = True
        handler = None

        def end():
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)

        def dumps():
            no_dumps(profile)
            if sys.platform == "darwin":
                frame_intervals.check(profile)

        try:
            handler = verify_handler(proc.pid, profile)
            if sys.platform == "win32":
                desktop = DesktopInput(proc.pid, allow_remote=True, require_remote=True)
            else:
                desktop = DesktopInput(proc.pid)
            yield proc, desktop
            failed = False
        finally:
            settle(failed, end, lambda: wind_down(handler, profile), dumps)


def address(server, route):
    return f"127.0.0.1:{server.server_address[1]}{route}"


def mark_onboarding_seen(profile, *, retries=10, sleep=time.sleep):
    """Seed Local State so a returning user skips first-run onboarding."""
    path = profile / "Local State"
    raw = None
    for attempt in range(retries):
        try:
            raw = path.read_text(encoding="utf8")
            break
        except FileNotFoundError:
            raw = None
            break
        except PermissionError as error:
            retryable = (
                sys.platform == "win32"
                and getattr(error, "winerror", None) in (None, 5, 32, 33)
            )
            if not retryable or attempt + 1 == retries:
                raise
            sleep(0.05 * (attempt + 1))
    data = json.loads(raw) if raw else {}
    if not isinstance(data, dict):
        data = {}
    zan = data.get("zan")
    if not isinstance(zan, dict):
        zan = {}
        data["zan"] = zan
    zan["onboarding_seen"] = True
    path.write_text(json.dumps(data), encoding="utf8")


def _start_save_session(exe, profile, lib, server, until):
    urls = ["http://" + address(server, route) for route in TITLES]
    # An existing user returning after a crash must skip first-run onboarding.
    (profile / "First Run").touch()
    mark_onboarding_seen(profile)
    launch_ctx = native_launch(exe, profile, lib, "--no-first-run", "--zan-no-onboarding", urls[0])
    proc, desktop = launch_ctx.__enter__()
    try:
        t_phase1 = time.monotonic()
        until("first native fixture tab", lambda: desktop.find(TITLES["/first"]), proc, 30)

        def first_checkpoint():
            _, plain, encrypted = fixture_state(profile, urls)
            return first_session_checkpoint(plain, encrypted)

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
        nav_ready_at = time.monotonic()
        print(f"[timing] unclean phase1_ms={(nav_ready_at - t_phase1) * 1000:.0f}", flush=True)
    except BaseException:
        launch_ctx.__exit__(*sys.exc_info())
        raise
    return launch_ctx, proc, urls, first, nav_ready_at


def _wait_roles_stop_aware(proc, stop_event, timeout=15.0):
    """Wait for initial GPU and renderer children while honoring stop_event."""
    end = time.monotonic() + timeout
    step = 0.025
    while True:
        if stop_event.is_set():
            return None
        if proc.poll() is not None:
            raise RuntimeError(f"Browser exited ({proc.returncode}) waiting for initial renderer and GPU")
        found = roles(proc.pid)
        if found:
            return found
        remaining = end - time.monotonic()
        if remaining <= 0:
            raise RuntimeError("Timed out waiting for initial renderer and GPU")
        if stop_event.wait(min(step, remaining)):
            return None
        step = min(step * 1.5, 0.1)


def _kill_and_verify_saved(
    proc, profile, urls, first, reason, deltas, stop_event, kill_lock, state, nav_ready_at,
):
    if stop_event.is_set():
        return False
    if _wait_roles_stop_aware(proc, stop_event) is None:
        return False
    if stop_event.is_set():
        return False
    no_dumps(profile)
    old = psutil.Process(proc.pid).children(recursive=True)
    print(
        "Session checkpoints:",
        first,
        fixture_state(profile, urls),
        f"delta={deltas}",
        f"reason={reason}",
        flush=True,
    )
    lock_ctx = kill_lock if kill_lock is not None else nullcontext()
    with lock_ctx:
        if stop_event.is_set():
            return False
        proc.kill()
        if proc.wait(timeout=12) == 0:
            raise RuntimeError("Expected abrupt exit")
        _, alive = psutil.wait_procs(old, timeout=10)
        if alive:
            raise RuntimeError(f"Previous browser still has live helper PIDs: {[p.pid for p in alive]}")
        killed_at_ms = (time.monotonic() - nav_ready_at) * 1000
        flush_ms = state.get("flush_ms") or 0.0
        state["killed"] = True
        state["killed_at_ms"] = killed_at_ms
        print(
            f"[timing] unclean killed_at_ms={killed_at_ms:.0f} post_flush_kill_ms={killed_at_ms - flush_ms:.0f}",
            flush=True,
        )
    return True


def _poll_session_flush(
    proc, profile, urls, first, server, nav_ready_at, stop_event, state, *,
    poll_interval=0.2, timeout=45.0, kill_lock=None, kill_early=False,
):
    high_water = {}
    last_growth_at = nav_ready_at
    last_status = ("not evaluated", {})
    try:
        while not stop_event.is_set():
            if proc.poll() is not None:
                state["error"] = RuntimeError(
                    f"Browser exited prematurely (rc={proc.returncode}) while waiting for second navigation save"
                )
                return
            now = time.monotonic()
            marker, sessions, encrypted = fixture_state(profile, urls)
            for name, size in encrypted.items():
                if name not in first["encrypted"]:
                    continue
                if size > high_water.get(name, size):
                    high_water[name] = size
                    last_growth_at = now
                else:
                    high_water.setdefault(name, size)
            with server.lock:
                all_hits = all(server.hits[route] for route in TITLES)
            ready, reason, deltas = session_flush_status(
                marker,
                sessions,
                encrypted,
                first["encrypted"],
                all_hits,
                now=now,
                nav_ready_at=nav_ready_at,
                last_growth_at=last_growth_at,
            )
            last_status = (reason, deltas)
            state["last_status"] = last_status
            if ready:
                flush_ms = (now - nav_ready_at) * 1000
                state["flush_ms"] = flush_ms
                print(f"[timing] unclean flush_ms={flush_ms:.0f} reason={reason}", flush=True)
                if kill_early:
                    if not _kill_and_verify_saved(
                        proc, profile, urls, first, reason, deltas, stop_event, kill_lock, state, nav_ready_at,
                    ):
                        return
                state["done"] = True
                return
            if now - nav_ready_at >= timeout:
                state["fixture_snapshot"] = (
                    fixture_state(profile, urls),
                    dict(server.hits),
                    deltas,
                    reason,
                )
                state["error"] = RuntimeError(
                    "Timed out waiting for second navigation saved with exit_type Crashed"
                )
                return
            stop_event.wait(poll_interval)
    except BaseException as exc:
        state["error"] = exc


def _finish_save_session(proc, profile, urls, first, state, poller, until, *, kill_lock=None):
    t_join = time.monotonic()
    poller.join()
    join_wait_ms = (time.monotonic() - t_join) * 1000
    print(f"[timing] unclean phase2_join_wait_ms={join_wait_ms:.0f}", flush=True)
    if state.get("error") is not None:
        snapshot = state.get("fixture_snapshot")
        if snapshot is not None:
            fixture, hits, deltas, reason = snapshot
            print("Fixture state:", fixture, hits, f"delta={deltas}", f"reason={reason}", flush=True)
        raise state["error"]
    if not state.get("done"):
        raise RuntimeError("Recovery flush waiter exited without completing")
    if state.get("killed"):
        return
    until("initial renderer and GPU", lambda: roles(proc.pid), proc)
    no_dumps(profile)
    old = psutil.Process(proc.pid).children(recursive=True)
    reason, deltas = state["last_status"]
    print(
        "Session checkpoints:",
        first,
        fixture_state(profile, urls),
        f"delta={deltas}",
        f"reason={reason}",
        flush=True,
    )
    lock_ctx = kill_lock if kill_lock is not None else nullcontext()
    with lock_ctx:
        proc.kill()
        if proc.wait(timeout=12) == 0:
            raise RuntimeError("Expected abrupt exit")
        _, alive = psutil.wait_procs(old, timeout=10)
        if alive:
            raise RuntimeError(f"Previous browser still has live helper PIDs: {[p.pid for p in alive]}")
        state["killed"] = True


def save_session(exe, profile, lib, server, until):
    launch_ctx, proc, urls, first, nav_ready_at = _start_save_session(exe, profile, lib, server, until)
    stop_event = threading.Event()
    kill_lock = threading.Lock()
    state = {
        "done": False,
        "killed": False,
        "error": None,
        "last_status": ("not evaluated", {}),
        "flush_ms": None,
        "killed_at_ms": None,
    }
    poller = threading.Thread(
        target=_poll_session_flush,
        args=(proc, profile, urls, first, server, nav_ready_at, stop_event, state),
        kwargs={"kill_lock": kill_lock, "kill_early": True},
        daemon=True,
    )
    poller.start()
    try:
        _finish_save_session(proc, profile, urls, first, state, poller, until, kill_lock=kill_lock)
    except BaseException:
        stop_event.set()
        poller.join(timeout=15)
        with kill_lock:
            launch_ctx.__exit__(*sys.exc_info())
        raise
    with kill_lock:
        launch_ctx.__exit__(None, None, None)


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
    mark_onboarding_seen(profile)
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


@contextmanager
def recovery_session(exe, lib, until):
    """Run unclean-recovery Phase 1 up front, poll disk flush in a daemon thread,
    and yield a finish() callable that runs Phase 2 (kill, wind_down, restart).
    All resources are always cleaned up on exit, even if the caller raises."""
    # HTTPServer would block on reverse DNS for the unused loopback hostname.
    with ThreadingTCPServer(("127.0.0.1", 0), Page) as server:
        server.daemon_threads = True
        server.hits, server.lock = Counter(), threading.Lock()
        serving = threading.Thread(target=server.serve_forever, daemon=True)
        serving.start()
        try:
            with scratch("zan-unclean-") as profile:
                launch_ctx, proc, urls, first, nav_ready_at = _start_save_session(
                    exe, profile, lib, server, until
                )
                stop_event = threading.Event()
                kill_lock = threading.Lock()
                state = {
                    "done": False,
                    "killed": False,
                    "error": None,
                    "last_status": ("not evaluated", {}),
                    "flush_ms": None,
                    "killed_at_ms": None,
                }
                poller = threading.Thread(
                    target=_poll_session_flush,
                    args=(proc, profile, urls, first, server, nav_ready_at, stop_event, state),
                    kwargs={"kill_lock": kill_lock, "kill_early": True},
                    daemon=True,
                )
                poller.start()
                first_closed = False
                finished = False

                def close_first(exc_type=None, exc=None, tb=None):
                    nonlocal first_closed
                    with kill_lock:
                        if first_closed:
                            return
                        first_closed = True
                        launch_ctx.__exit__(exc_type, exc, tb)

                def finish():
                    nonlocal finished
                    if finished:
                        return
                    _finish_save_session(proc, profile, urls, first, state, poller, until, kill_lock=kill_lock)
                    close_first(None, None, None)
                    t_restart = time.monotonic()
                    native_restart(exe, profile, lib, server, until)
                    print(
                        f"[timing] unclean phase2_restart_ms={(time.monotonic() - t_restart) * 1000:.0f}",
                        flush=True,
                    )
                    print("PASS both native rows and both fresh loopback requests after abrupt exit", flush=True)
                    finished = True

                try:
                    yield finish
                except BaseException as exc:
                    stop_event.set()
                    poller.join(timeout=15)
                    close_first(type(exc), exc, exc.__traceback__)
                    raise
                else:
                    if not finished:
                        stop_event.set()
                        poller.join(timeout=15)
                        close_first(RuntimeError, RuntimeError("recovery_session exited before finish()"), None)
        finally:
            server.shutdown()
            serving.join()


def verify_recovery(exe, lib, until):
    with recovery_session(exe, lib, until) as finish:
        finish()
